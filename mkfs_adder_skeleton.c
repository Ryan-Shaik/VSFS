#define _FILE_OFFSET_BITS 64
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <time.h>
#include <sys/stat.h>

#define BS 4096u
#define INODE_SIZE 128u
#define ROOT_INO 1u
#define DIRECT_MAX 12

#pragma pack(push, 1)
typedef struct {
    uint32_t magic;               // 0x4D565346
    uint32_t version;             // 1
    uint32_t block_size;          // 4096
    uint64_t total_blocks;        // size_kib * 1024 / 4096
    uint64_t inode_count;         // Number of inodes
    uint64_t inode_bitmap_start;  // Block number where inode bitmap starts
    uint64_t inode_bitmap_blocks; // Number of blocks for inode bitmap
    uint64_t data_bitmap_start;   // Block number where data bitmap starts
    uint64_t data_bitmap_blocks;  // Number of blocks for data bitmap
    uint64_t inode_table_start;   // Block number where inode table starts
    uint64_t inode_table_blocks;  // Number of blocks for inode table
    uint64_t data_region_start;   // Block number where data region starts
    uint64_t data_region_blocks;  // Number of blocks in data region
    uint64_t root_inode;          // Root inode number (1)
    uint64_t mtime_epoch;         // Build time (Unix Epoch)
    uint32_t flags;               // 0
    uint32_t checksum;            // crc32(superblock[0..4091])
} superblock_t;
#pragma pack(pop)
_Static_assert(sizeof(superblock_t) == 116, "superblock must fit in one block");

#pragma pack(push,1)
typedef struct {
    uint16_t mode;                // File type and permissions
    uint16_t links;               // Hard link count
    uint32_t uid;                 // User ID (0)
    uint32_t gid;                 // Group ID (0)
    uint64_t size_bytes;          // File size in bytes
    uint64_t atime;               // Access time (Unix Epoch)
    uint64_t mtime;               // Modify time (Unix Epoch)
    uint64_t ctime;               // Create time (Unix Epoch)
    uint32_t direct[12];          // Direct block pointers
    uint32_t reserved_0;          // 0
    uint32_t reserved_1;          // 0
    uint32_t reserved_2;          // 0
    uint32_t proj_id;             // Group ID
    uint32_t uid16_gid16;         // 0
    uint64_t xattr_ptr;           // 0
    uint64_t inode_crc;           // low 4 bytes store crc32 of bytes [0..119]; high 4 bytes 0
} inode_t;
#pragma pack(pop)
_Static_assert(sizeof(inode_t)==INODE_SIZE, "inode size mismatch");

#pragma pack(push,1)
typedef struct {
    uint32_t inode_no;            // Inode number (0 if free)
    uint8_t type;                 // 1=file, 2=dir
    char name[58];                // Filename
    uint8_t checksum;             // XOR of bytes 0..62
} dirent64_t;
#pragma pack(pop)
_Static_assert(sizeof(dirent64_t)==64, "dirent size mismatch");

// ==========================DO NOT CHANGE THIS PORTION=========================
// These functions are there for your help. You should refer to the specifications to see how you can use them.
// ====================================CRC32====================================
uint32_t CRC32_TAB[256];
void crc32_init(void){
    for (uint32_t i=0;i<256;i++){
        uint32_t c=i;
        for(int j=0;j<8;j++) c = (c&1)?(0xEDB88320u^(c>>1)):(c>>1);
        CRC32_TAB[i]=c;
    }
}
uint32_t crc32(const void* data, size_t n){
    const uint8_t* p=(const uint8_t*)data; uint32_t c=0xFFFFFFFFu;
    for(size_t i=0;i<n;i++) c = CRC32_TAB[(c^p[i])&0xFF] ^ (c>>8);
    return c ^ 0xFFFFFFFFu;
}
// ====================================CRC32====================================

// WARNING: CALL THIS ONLY AFTER ALL OTHER SUPERBLOCK ELEMENTS HAVE BEEN FINALIZED
static uint32_t superblock_crc_finalize(superblock_t *sb) {
    sb->checksum = 0;
    uint32_t s = crc32((void *) sb, BS - 4);
    sb->checksum = s;
    return s;
}

// WARNING: CALL THIS ONLY AFTER ALL OTHER SUPERBLOCK ELEMENTS HAVE BEEN FINALIZED
void inode_crc_finalize(inode_t* ino){
    uint8_t tmp[INODE_SIZE]; 
    memcpy(tmp, ino, INODE_SIZE);
    // zero crc area before computing
    memset(&tmp[120], 0, 8);
    uint32_t c = crc32(tmp, 120);
    ino->inode_crc = (uint64_t)c; // low 4 bytes carry the crc
}

// WARNING: CALL THIS ONLY AFTER ALL OTHER SUPERBLOCK ELEMENTS HAVE BEEN FINALIZED
void dirent_checksum_finalize(dirent64_t* de) {
    const uint8_t* p = (const uint8_t*)de;
    uint8_t x = 0;
    for (int i = 0; i < 63; i++) x ^= p[i];   // covers ino(4) + type(1) + name(58)
    de->checksum = x;
}

// Parse command line arguments
int parse_arguments(int argc, char *argv[], char **input_file, char **output_file, char **file_to_add) {
    *input_file = NULL;
    *output_file = NULL;
    *file_to_add = NULL;
    
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--input") == 0 && i + 1 < argc) {
            *input_file = argv[i + 1];
            i++;
        } else if (strcmp(argv[i], "--output") == 0 && i + 1 < argc) {
            *output_file = argv[i + 1];
            i++;
        } else if (strcmp(argv[i], "--file") == 0 && i + 1 < argc) {
            *file_to_add = argv[i + 1];
            i++;
        }
    }
    
    if (!*input_file || !*output_file || !*file_to_add) {
        fprintf(stderr, "Usage: --input <image> --output <image> --file <filename>\n");
        return 1;
    }
    
    return 0;
}

// Find free inode in bitmap
int find_free_inode(uint8_t *bitmap, int max_inodes) {
    for (int i = 0; i < max_inodes; i++) {
        int byte_pos = i / 8;
        int bit_pos = i % 8;
        if (!(bitmap[byte_pos] & (1 << bit_pos))) {
            return i + 1; // Return 1-indexed inode number
        }
    }
    return -1;
}

// Find free data block in bitmap
int find_free_data_block(uint8_t *bitmap, int max_blocks) {
    for (int i = 0; i < max_blocks; i++) {
        int byte_pos = i / 8;
        int bit_pos = i % 8;
        if (!(bitmap[byte_pos] & (1 << bit_pos))) {
            return i; // Return 0-indexed block number
        }
    }
    return -1;
}

// Set bit in bitmap
void set_bitmap_bit(uint8_t *bitmap, int bit_num) {
    int byte_pos = bit_num / 8;
    int bit_pos = bit_num % 8;
    bitmap[byte_pos] |= (1 << bit_pos);
}

// Create new file inode
inode_t create_file_inode(uint64_t file_size, uint32_t *data_blocks, int num_blocks) {
    inode_t inode;
    memset(&inode, 0, sizeof(inode));
    
    inode.mode = 0100000;      // Regular file
    inode.links = 1;
    inode.uid = 0;
    inode.gid = 0;
    inode.size_bytes = file_size;
    inode.atime = time(NULL);
    inode.mtime = time(NULL);
    inode.ctime = time(NULL);
    inode.proj_id = 0;
    
    for (int i = 0; i < num_blocks && i < DIRECT_MAX; i++) {
        inode.direct[i] = data_blocks[i];
    }
    for (int i = num_blocks; i < DIRECT_MAX; i++) {
        inode.direct[i] = 0;
    }
    
    inode_crc_finalize(&inode);
    return inode;
}

// Create directory entry
dirent64_t create_directory_entry(uint32_t inode_num, const char *filename) {
    dirent64_t entry;
    memset(&entry, 0, sizeof(entry));
    
    entry.inode_no = inode_num;
    entry.type = 1; // File
    strncpy(entry.name, filename, 57);
    entry.name[57] = '\0';
    
    dirent_checksum_finalize(&entry);
    return entry;
}

int main(int argc, char *argv[]) {
    crc32_init();
    
    // Parse command line arguments
    char *input_file, *output_file, *file_to_add;
    if (parse_arguments(argc, argv, &input_file, &output_file, &file_to_add) != 0) {
        return 1;
    }
    
    // Check if source file exists
    struct stat file_stat;
    if (stat(file_to_add, &file_stat) != 0) {
        perror("Source file not found");
        return 1;
    }
    
    uint64_t file_size = file_stat.st_size;
    int blocks_needed = (file_size + BS - 1) / BS;
    
    if (blocks_needed > DIRECT_MAX) {
        fprintf(stderr, "Error: File too large (max %d blocks)\n", DIRECT_MAX);
        return 1;
    }
    
    // Copy input image to output image
    FILE *input_fp = fopen(input_file, "rb");
    FILE *output_fp = fopen(output_file, "wb");
    if (!input_fp || !output_fp) {
        perror("Failed to open files");
        return 1;
    }
    
    char buffer[8192];
    size_t bytes;
    while ((bytes = fread(buffer, 1, sizeof(buffer), input_fp)) > 0) {
        fwrite(buffer, 1, bytes, output_fp);
    }
    fclose(input_fp);
    fclose(output_fp);
    
    // Reopen output for modification
    output_fp = fopen(output_file, "r+b");
    if (!output_fp) {
        perror("Failed to reopen output file");
        return 1;
    }
    
    // Read superblock
    superblock_t sb;
    fread(&sb, sizeof(sb), 1, output_fp);
    
    if (sb.magic != 0x4D565346) {
        fprintf(stderr, "Error: Invalid filesystem\n");
        fclose(output_fp);
        return 1;
    }
    
    // Read bitmaps
    uint8_t inode_bitmap[BS];
    uint8_t data_bitmap[BS];
    
    fseek(output_fp, sb.inode_bitmap_start * BS, SEEK_SET);
    fread(inode_bitmap, BS, 1, output_fp);
    
    fseek(output_fp, sb.data_bitmap_start * BS, SEEK_SET);
    fread(data_bitmap, BS, 1, output_fp);
    
    // Find free inode
    int free_inode = find_free_inode(inode_bitmap, sb.inode_count);
    if (free_inode == -1) {
        fprintf(stderr, "Error: No free inodes\n");
        fclose(output_fp);
        return 1;
    }
    
    // Find free data blocks
    uint32_t data_blocks[DIRECT_MAX];
    for (int i = 0; i < blocks_needed; i++) {
        int free_block = find_free_data_block(data_bitmap, sb.data_region_blocks);
        if (free_block == -1) {
            fprintf(stderr, "Error: No free data blocks\n");
            fclose(output_fp);
            return 1;
        }
        data_blocks[i] = sb.data_region_start + free_block;
        set_bitmap_bit(data_bitmap, free_block);
    }
    
    // Mark inode as used
    set_bitmap_bit(inode_bitmap, free_inode - 1);
    
    // Read inode table
    size_t inode_table_size = sb.inode_table_blocks * BS;
    inode_t *inode_table = malloc(inode_table_size);
    
    fseek(output_fp, sb.inode_table_start * BS, SEEK_SET);
    fread(inode_table, inode_table_size, 1, output_fp);
    
    // Create new inode
    inode_table[free_inode - 1] = create_file_inode(file_size, data_blocks, blocks_needed);
    
    // Update root directory links
    inode_table[0].links++;
    inode_crc_finalize(&inode_table[0]);
    
    // Write file data to allocated blocks
    FILE *source_fp = fopen(file_to_add, "rb");
    for (int i = 0; i < blocks_needed; i++) {
        uint8_t block_data[BS] = {0};
        size_t read_size = (i == blocks_needed - 1) ? 
                          (file_size % BS == 0 ? BS : file_size % BS) : BS;
        
        fread(block_data, 1, read_size, source_fp);
        
        fseek(output_fp, data_blocks[i] * BS, SEEK_SET);
        fwrite(block_data, BS, 1, output_fp);
    }
    fclose(source_fp);
    
    // Add directory entry to root directory
    uint8_t root_dir_block[BS];
    fseek(output_fp, sb.data_region_start * BS, SEEK_SET);
    fread(root_dir_block, BS, 1, output_fp);
    
    dirent64_t *entries = (dirent64_t *)root_dir_block;
    int free_slot = -1;
    
    // Find free directory slot
    for (int i = 0; i < BS / sizeof(dirent64_t); i++) {
        if (entries[i].inode_no == 0) {
            free_slot = i;
            break;
        }
        if (strcmp(entries[i].name, file_to_add) == 0) {
            fprintf(stderr, "Error: File already exists\n");
            fclose(output_fp);
            free(inode_table);
            return 1;
        }
    }
    
    if (free_slot == -1) {
        fprintf(stderr, "Error: Directory full\n");
        fclose(output_fp);
        free(inode_table);
        return 1;
    }
    
    // Create and add directory entry
    entries[free_slot] = create_directory_entry(free_inode, file_to_add);
    
    // Write everything back
    fseek(output_fp, sb.inode_bitmap_start * BS, SEEK_SET);
    fwrite(inode_bitmap, BS, 1, output_fp);
    
    fseek(output_fp, sb.data_bitmap_start * BS, SEEK_SET);
    fwrite(data_bitmap, BS, 1, output_fp);
    
    fseek(output_fp, sb.inode_table_start * BS, SEEK_SET);
    fwrite(inode_table, inode_table_size, 1, output_fp);
    
    fseek(output_fp, sb.data_region_start * BS, SEEK_SET);
    fwrite(root_dir_block, BS, 1, output_fp);
    
    fclose(output_fp);
    free(inode_table);
    
    printf("Successfully added '%s' to filesystem\n", file_to_add);
    return 0;
}
