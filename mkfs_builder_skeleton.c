// Build: gcc -O2 -std=c17 -Wall -Wextra mkfs_builder.c -o mkfs_builder
#define _FILE_OFFSET_BITS 64
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <inttypes.h>
#include <errno.h>
#include <time.h>
#include <assert.h>

#define BS 4096u               // block size
#define INODE_SIZE 128u
#define ROOT_INO 1u

uint64_t g_random_seed = 0;

#pragma pack(push, 1)
typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t block_size;
    uint64_t total_blocks;
    uint64_t inode_count;
    uint64_t inode_bitmap_start;
    uint64_t inode_bitmap_blocks;
    uint64_t data_bitmap_start;
    uint64_t data_bitmap_blocks;
    uint64_t inode_table_start;
    uint64_t inode_table_blocks;
    uint64_t data_region_start;
    uint64_t data_region_blocks;
    uint64_t root_inode;
    uint64_t mtime_epoch;
    uint32_t flags;  // Fixed typo: was "flgs"
    uint32_t checksum;
} superblock_t;
#pragma pack(pop)
_Static_assert(sizeof(superblock_t) == 116, "superblock must fit in one block");

#pragma pack(push,1)
typedef struct {
    uint16_t mode;
    uint16_t links;
    uint32_t uid;
    uint32_t gid;
    uint64_t size_bytes;
    uint64_t atime;
    uint64_t mtime;
    uint64_t ctime;
    uint32_t direct[12];
    uint32_t reserved_0;
    uint32_t reserved_1;
    uint32_t reserved_2;
    uint32_t proj_id;
    uint32_t uid16_gid16;
    uint64_t xattr_ptr;
    uint64_t inode_crc;
} inode_t;
#pragma pack(pop)
_Static_assert(sizeof(inode_t)==INODE_SIZE, "inode size mismatch");

#pragma pack(push,1)
typedef struct {
    uint32_t inode_no;
    uint8_t type;
    char name[58];
    uint8_t checksum;
} dirent64_t;
#pragma pack(pop)
_Static_assert(sizeof(dirent64_t)==64, "dirent size mismatch");

// CRC functions (unchanged)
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

static uint32_t superblock_crc_finalize(superblock_t *sb) {
    sb->checksum = 0;
    uint32_t s = crc32((void *) sb, BS - 4);
    sb->checksum = s;
    return s;
}

void inode_crc_finalize(inode_t* ino){
    uint8_t tmp[INODE_SIZE]; memcpy(tmp, ino, INODE_SIZE);
    memset(&tmp[120], 0, 8);
    uint32_t c = crc32(tmp, 120);
    ino->inode_crc = (uint64_t)c;
}

void dirent_checksum_finalize(dirent64_t* de) {
    const uint8_t* p = (const uint8_t*)de;
    uint8_t x = 0;
    for (int i = 0; i < 63; i++) x ^= p[i];
    de->checksum = x;
}

int main(int argc, char *argv[]) {  
    crc32_init();
    
    // Parse CLI parameters
    char *image_name = NULL;
    uint32_t size_kib = 0;
    uint32_t inode_count = 0;
    
    // Simple CLI parsing (you may want to make this more robust)
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--image") == 0 && i + 1 < argc) {
            image_name = argv[i + 1];
            i++;
        } else if (strcmp(argv[i], "--size-kib") == 0 && i + 1 < argc) {
            size_kib = atoi(argv[i + 1]);
            i++;
        } else if (strcmp(argv[i], "--inodes") == 0 && i + 1 < argc) {
            inode_count = atoi(argv[i + 1]);
            i++;
        }
    }
    
    
    if (!image_name) {
        fprintf(stderr, "Error: --image parameter required\n");
        return 1;
    }
    
    if (size_kib < 180 || size_kib > 4096) {
        fprintf(stderr, "Error: --size-kib must be between 180 and 4096\n");
        return 1;
    }

    if (inode_count < 128 || inode_count > 512) {
        fprintf(stderr, "Error: --inodes must be between 128 and 512\n");
        return 1;
    }
    
    // Initialize superblock
    superblock_t superblock;
    memset(&superblock, 0, sizeof(superblock));
    
    superblock.magic = 0x4D565346;
    superblock.version = 1;
    superblock.block_size = BS;
    superblock.total_blocks = (uint64_t)(size_kib * 1024) / BS;
    superblock.inode_count = inode_count;
    superblock.inode_bitmap_start = 1;
    superblock.inode_bitmap_blocks = 1;
    superblock.data_bitmap_start = 2;
    superblock.data_bitmap_blocks = 1;
    superblock.inode_table_start = 3;
    superblock.inode_table_blocks = (inode_count + 31) / 32;
    superblock.data_region_start = superblock.inode_table_start + superblock.inode_table_blocks;
    superblock.data_region_blocks = superblock.total_blocks - superblock.data_region_start;
    superblock.root_inode = ROOT_INO;
    superblock.mtime_epoch = time(NULL);
    superblock.flags = 0;  
    
    superblock_crc_finalize(&superblock);
    
    
    inode_t *inode_table = calloc(inode_count, sizeof(inode_t));
    if (!inode_table) {
        fprintf(stderr, "Failed to allocate inode table\n");
        return 1;
    }
    
    
    inode_table[0].mode = 0040000;
    inode_table[0].links = 2;
    inode_table[0].uid = 0;  
    inode_table[0].gid = 0;
    inode_table[0].size_bytes = BS;
    inode_table[0].atime = time(NULL);
    inode_table[0].mtime = time(NULL);
    inode_table[0].ctime = time(NULL);
    inode_table[0].direct[0] = superblock.data_region_start;
    inode_table[0].proj_id = 0;  
    
    inode_crc_finalize(&inode_table[0]);
    
    
    dirent64_t dot_entry, dotdot_entry;
    memset(&dot_entry, 0, sizeof(dot_entry));
    memset(&dotdot_entry, 0, sizeof(dotdot_entry));
    
    dot_entry.inode_no = ROOT_INO;
    dot_entry.type = 2;
    strcpy(dot_entry.name, ".");
    dirent_checksum_finalize(&dot_entry);
    
    dotdot_entry.inode_no = ROOT_INO;
    dotdot_entry.type = 2;
    strcpy(dotdot_entry.name, "..");  
    dirent_checksum_finalize(&dotdot_entry);
    
    
    uint8_t inode_bitmap[BS] = {0};
    uint8_t data_bitmap[BS] = {0};
    
    inode_bitmap[0] |= 0x01;  
    data_bitmap[0] |= 0x01;   
    
    // Write to file
    FILE *fp = fopen(image_name, "wb");
    if (!fp) {
        perror("Failed to create image file");
        free(inode_table);
        return 1;
    }
    
    
    fwrite(&superblock, sizeof(superblock), 1, fp);
    char padding[BS - sizeof(superblock)] = {0};
    fwrite(padding, sizeof(padding), 1, fp);
    
    
    fwrite(inode_bitmap, BS, 1, fp);
    
    
    fwrite(data_bitmap, BS, 1, fp);
    
    
    size_t inode_table_size = superblock.inode_table_blocks * BS;
    fwrite(inode_table, 1, inode_table_size, fp);
    
    
    fwrite(&dot_entry, sizeof(dot_entry), 1, fp);
    fwrite(&dotdot_entry, sizeof(dotdot_entry), 1, fp);
    
    
    size_t used_in_block = sizeof(dot_entry) + sizeof(dotdot_entry);
    size_t padding_size = BS - used_in_block;
    char data_padding[BS] = {0};  
    fwrite(data_padding, padding_size, 1, fp);
    
    fclose(fp);
    free(inode_table);
    
    printf("Filesystem created: %s (%u KB, %u inodes)\n", 
           image_name, size_kib, inode_count);
    
    return 0;
}