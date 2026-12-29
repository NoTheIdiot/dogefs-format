#include <dirent.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define DOGEFS_BLOCK_SIZE        4096
#define DOGEFS_ENTRIES_PER_BLOCK (DOGEFS_BLOCK_SIZE / sizeof(file_entry))       // 64
#define DOGEFS_FREE_SLOTS        (DOGEFS_BLOCK_SIZE / sizeof(free_block_entry)) // 256
#define DOGEFS_MAX_NAME          40

typedef struct __attribute__((packed)) {
    uint8_t  magic[12];           // 0x99, then "DOGEFS HUH\0"
    uint16_t block_size;          // 4096
    uint16_t reserved;            // 0
    uint64_t total_blocks;        // amount of drive space
    uint64_t free_tracking_block; // 1
    uint64_t root_block;          // 2
    uint64_t next_free_block;     // allocation hint pointer
    char     drive_name[16];      // volume label
} drive_information;              // 64 bytes

enum {
    FREE_ENTRY       = 0x00,
    FILE_ENTRY       = 0x01,
    FOLDER_ENTRY     = 0x02,
    DIR_HEADER_ENTRY = 0x03,
};

typedef struct __attribute__((packed)) {
    uint8_t  type;
    uint8_t  flags;
    uint16_t reserved;
    uint32_t block_count;
    uint64_t start_block;
    uint64_t size;
    char     name[DOGEFS_MAX_NAME];
} file_entry;                     // 64 bytes

typedef struct __attribute__((packed)) {
    uint64_t start_block;
    uint64_t block_count;
} free_block_entry;               // 16 bytes

_Static_assert(sizeof(drive_information) == 64, "drive_information must be 64 bytes");
_Static_assert(sizeof(file_entry)        == 64, "file_entry must be 64 bytes");
_Static_assert(sizeof(free_block_entry)  == 16, "free_block_entry must be 16 bytes");

static const uint8_t DOGEFS_MAGIC[12] = {
    0x99, 'D', 'O', 'G', 'E', 'F', 'S', ' ', 'H', 'U', 'H', 0
};

typedef struct {
    FILE    *fp;
    uint64_t part_offset;
    uint64_t total_blocks;
    uint64_t next_free;
} img_ctx_t;

static void write_block(img_ctx_t *ctx, uint64_t block_num, const void *buf) {
    if (block_num >= ctx->total_blocks) {
        fprintf(stderr, "error: block %llu out of bounds (max %llu)\n",
                (unsigned long long)block_num, (unsigned long long)ctx->total_blocks);
        exit(1);
    }
    if (fseeko(ctx->fp, (off_t)(ctx->part_offset + block_num * DOGEFS_BLOCK_SIZE), SEEK_SET) != 0 ||
        fwrite(buf, 1, DOGEFS_BLOCK_SIZE, ctx->fp) != DOGEFS_BLOCK_SIZE) {
        perror("write_block");
        exit(1);
    }
}

static int read_block(img_ctx_t *ctx, uint64_t block_num, void *buf) {
    if (block_num >= ctx->total_blocks) return -1;
    if (fseeko(ctx->fp, (off_t)(ctx->part_offset + block_num * DOGEFS_BLOCK_SIZE), SEEK_SET) != 0 ||
        fread(buf, 1, DOGEFS_BLOCK_SIZE, ctx->fp) != DOGEFS_BLOCK_SIZE) {
        return -1;
    }
    return 0;
}

static uint64_t alloc_contiguous(img_ctx_t *ctx, uint64_t count) {
    if (ctx->next_free + count > ctx->total_blocks) {
        fprintf(stderr, "error: partition full (need %llu blocks)\n", (unsigned long long)count);
        exit(1);
    }
    uint64_t start = ctx->next_free;
    ctx->next_free += count;
    return start;
}

static void init_dir_block(img_ctx_t *ctx, uint64_t block_num) {
    file_entry entries[DOGEFS_ENTRIES_PER_BLOCK];
    memset(entries, 0, sizeof(entries));
    entries[0].type        = DIR_HEADER_ENTRY;
    entries[0].start_block = 0;
    strcpy(entries[0].name, ".");
    write_block(ctx, block_num, entries);
}

static void insert_dir_entry(img_ctx_t *ctx, uint64_t dir_head, const file_entry *new_ent) {
    file_entry entries[DOGEFS_ENTRIES_PER_BLOCK];
    uint64_t cur = dir_head;

    while (cur != 0) {
        if (read_block(ctx, cur, entries) < 0) {
            perror("read_block");
            exit(1);
        }
        for (uint32_t i = 1; i < DOGEFS_ENTRIES_PER_BLOCK; i++) {
            if (entries[i].type == FREE_ENTRY) {
                entries[i] = *new_ent;
                write_block(ctx, cur, entries);
                return;
            }
        }
        uint64_t next = entries[0].start_block;
        if (next == 0) {
            next = alloc_contiguous(ctx, 1);
            init_dir_block(ctx, next);
            entries[0].start_block = next;
            write_block(ctx, cur, entries);
        }
        cur = next;
    }
}

static void pack_host_file(img_ctx_t *ctx, uint64_t target_dir, const char *host_path, const char *name) {
    if (strlen(name) >= DOGEFS_MAX_NAME) {
        fprintf(stderr, "warning: skipping '%s' (name > 39 chars)\n", name);
        return;
    }

    FILE *in = fopen(host_path, "rb");
    if (!in) {
        perror(host_path);
        exit(1);
    }
    fseeko(in, 0, SEEK_END);
    uint64_t fsize = (uint64_t)ftello(in);
    fseeko(in, 0, SEEK_SET);

    uint64_t blocks = (fsize == 0) ? 1 : ((fsize + DOGEFS_BLOCK_SIZE - 1) / DOGEFS_BLOCK_SIZE);
    uint64_t start  = alloc_contiguous(ctx, blocks);

    uint8_t blk[DOGEFS_BLOCK_SIZE];
    for (uint64_t b = 0; b < blocks; b++) {
        memset(blk, 0, DOGEFS_BLOCK_SIZE);
        size_t n = fread(blk, 1, DOGEFS_BLOCK_SIZE, in);
        (void)n;
        write_block(ctx, start + b, blk);
    }
    fclose(in);

    file_entry ent;
    memset(&ent, 0, sizeof(ent));
    ent.type        = FILE_ENTRY;
    ent.block_count = (uint32_t)blocks;
    ent.start_block = start;
    ent.size        = fsize;
    strcpy(ent.name, name);
    insert_dir_entry(ctx, target_dir, &ent);
    printf("  + file %-24s (%llu bytes, %llu blocks @ %llu)\n",
           name, (unsigned long long)fsize, (unsigned long long)blocks, (unsigned long long)start);
}

static void pack_host_dir(img_ctx_t *ctx, uint64_t target_dir, const char *host_dir) {
    DIR *d = opendir(host_dir);
    if (!d) {
        perror(host_dir);
        exit(1);
    }
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;

        char full[1024];
        snprintf(full, sizeof(full), "%s/%s", host_dir, de->d_name);

        struct stat st;
        if (stat(full, &st) != 0) continue;

        if (S_ISDIR(st.st_mode)) {
            if (strlen(de->d_name) >= DOGEFS_MAX_NAME) continue;
            uint64_t sub_blk = alloc_contiguous(ctx, 1);
            init_dir_block(ctx, sub_blk);

            file_entry ent;
            memset(&ent, 0, sizeof(ent));
            ent.type        = FOLDER_ENTRY;
            ent.block_count = 1;
            ent.start_block = sub_blk;
            strcpy(ent.name, de->d_name);
            insert_dir_entry(ctx, target_dir, &ent);
            printf("  + dir  %s/ (@ block %llu)\n", de->d_name, (unsigned long long)sub_blk);

            pack_host_dir(ctx, sub_blk, full);
        } else if (S_ISREG(st.st_mode)) {
            pack_host_file(ctx, target_dir, full, de->d_name);
        }
    }
    closedir(d);
}

static int load_superblock(FILE *fp, uint64_t part_offset, drive_information *out_di) {
    uint8_t blk[DOGEFS_BLOCK_SIZE];
    if (fseeko(fp, (off_t)part_offset, SEEK_SET) != 0 ||
        fread(blk, 1, DOGEFS_BLOCK_SIZE, fp) != DOGEFS_BLOCK_SIZE) {
        fprintf(stderr, "error: failed to read superblock at offset %llu\n",
                (unsigned long long)part_offset);
        return -1;
    }
    drive_information *di = (drive_information *)blk;
    if (memcmp(di->magic, DOGEFS_MAGIC, 12) != 0) {
        fprintf(stderr, "error: invalid dogeFS magic at offset %llu\n",
                (unsigned long long)part_offset);
        return -1;
    }
    if (di->block_size != DOGEFS_BLOCK_SIZE || di->total_blocks < 3) {
        fprintf(stderr, "error: corrupt superblock geometry\n");
        return -1;
    }
    *out_di = *di;
    out_di->drive_name[15] = '\0';
    return 0;
}

static void list_dir_recursive(img_ctx_t *ctx, uint64_t dir_head, int depth) {
    file_entry entries[DOGEFS_ENTRIES_PER_BLOCK];
    uint64_t cur = dir_head;

    while (cur != 0) {
        if (read_block(ctx, cur, entries) < 0) {
            fprintf(stderr, "error: failed reading directory block %llu\n", (unsigned long long)cur);
            return;
        }
        for (uint32_t i = 1; i < DOGEFS_ENTRIES_PER_BLOCK; i++) {
            if (entries[i].type == FREE_ENTRY) continue;
            for (int d = 0; d < depth; d++) printf("  ");

            if (entries[i].type == FOLDER_ENTRY) {
                printf("[DIR]  %s/  (block %llu)\n",
                       entries[i].name, (unsigned long long)entries[i].start_block);
                list_dir_recursive(ctx, entries[i].start_block, depth + 1);
            } else if (entries[i].type == FILE_ENTRY) {
                printf("[FILE] %-24s  %10llu bytes  (%u blocks @ %llu)\n",
                       entries[i].name,
                       (unsigned long long)entries[i].size,
                       entries[i].block_count,
                       (unsigned long long)entries[i].start_block);
            } else {
                printf("[????] unknown entry type 0x%02x at slot %u\n", entries[i].type, i);
            }
        }
        cur = (entries[0].type == DIR_HEADER_ENTRY) ? entries[0].start_block : 0;
    }
}

static int verify_dir_recursive(img_ctx_t *ctx, uint64_t dir_head, uint8_t *owner_map, int *errors) {
    file_entry entries[DOGEFS_ENTRIES_PER_BLOCK];
    uint64_t cur = dir_head;

    while (cur != 0) {
        if (cur >= ctx->total_blocks) {
            fprintf(stderr, "FSCK ERROR: directory chain points out of bounds (%llu)\n",
                    (unsigned long long)cur);
            (*errors)++;
            return -1;
        }
        if (owner_map[cur] != 0) {
            fprintf(stderr, "FSCK ERROR: block %llu claimed multiple times (owner=%u)\n",
                    (unsigned long long)cur, owner_map[cur]);
            (*errors)++;
            return -1;
        }
        owner_map[cur] = 2;

        if (read_block(ctx, cur, entries) < 0) {
            fprintf(stderr, "FSCK ERROR: unreadable directory block %llu\n", (unsigned long long)cur);
            (*errors)++;
            return -1;
        }
        if (entries[0].type != DIR_HEADER_ENTRY) {
            fprintf(stderr, "FSCK ERROR: block %llu missing DIR_HEADER_ENTRY in slot 0\n",
                    (unsigned long long)cur);
            (*errors)++;
        }

        for (uint32_t i = 1; i < DOGEFS_ENTRIES_PER_BLOCK; i++) {
            if (entries[i].type == FREE_ENTRY) continue;

            if (entries[i].type == FOLDER_ENTRY) {
                verify_dir_recursive(ctx, entries[i].start_block, owner_map, errors);
            } else if (entries[i].type == FILE_ENTRY) {
                uint64_t needed = (entries[i].size == 0)
                                      ? 0
                                      : ((entries[i].size + DOGEFS_BLOCK_SIZE - 1) / DOGEFS_BLOCK_SIZE);
                if (entries[i].block_count < needed) {
                    fprintf(stderr, "FSCK ERROR: file '%s' size %llu exceeds block_count %u\n",
                            entries[i].name, (unsigned long long)entries[i].size, entries[i].block_count);
                    (*errors)++;
                }
                for (uint64_t b = 0; b < entries[i].block_count; b++) {
                    uint64_t blk = entries[i].start_block + b;
                    if (blk >= ctx->total_blocks) {
                        fprintf(stderr, "FSCK ERROR: file '%s' block %llu out of bounds\n",
                                entries[i].name, (unsigned long long)blk);
                        (*errors)++;
                        break;
                    }
                    if (owner_map[blk] != 0) {
                        fprintf(stderr, "FSCK ERROR: file '%s' overlaps block %llu (owner=%u)\n",
                                entries[i].name, (unsigned long long)blk, owner_map[blk]);
                        (*errors)++;
                    }
                    owner_map[blk] = 1;
                }
            }
        }
        cur = entries[0].start_block;
    }
    return 0;
}

static int cmd_list_or_verify(const char *img_path, uint64_t part_offset, int do_list, int do_verify) {
    FILE *fp = fopen(img_path, "rb");
    if (!fp) {
        perror(img_path);
        return 1;
    }

    drive_information di;
    if (load_superblock(fp, part_offset, &di) < 0) {
        fclose(fp);
        return 1;
    }

    img_ctx_t ctx = {
        .fp           = fp,
        .part_offset  = part_offset,
        .total_blocks = di.total_blocks,
        .next_free    = di.next_free_block,
    };

    printf("dogeFS Volume: '%s' | %llu blocks (%llu KiB) | root=%llu | next_free=%llu\n",
           di.drive_name,
           (unsigned long long)di.total_blocks,
           (unsigned long long)(di.total_blocks * 4),
           (unsigned long long)di.root_block,
           (unsigned long long)di.next_free_block);

    if (do_list) {
        printf("\nContents:\n");
        list_dir_recursive(&ctx, di.root_block, 1);
    }

    int errors = 0;
    if (do_verify) {
        uint8_t *owner_map = calloc(di.total_blocks, 1);
        if (!owner_map) {
            perror("calloc");
            fclose(fp);
            return 1;
        }
        owner_map[0]                      = 9;
        owner_map[di.free_tracking_block] = 9;

        verify_dir_recursive(&ctx, di.root_block, owner_map, &errors);

        free_block_entry free_list[DOGEFS_FREE_SLOTS];
        if (read_block(&ctx, di.free_tracking_block, free_list) < 0) {
            fprintf(stderr, "FSCK ERROR: cannot read free_tracking_block\n");
            errors++;
        } else {
            uint64_t prev_end = 0;
            for (size_t i = 0; i < DOGEFS_FREE_SLOTS; i++) {
                if (free_list[i].block_count == 0) continue;
                if (free_list[i].start_block < prev_end) {
                    fprintf(stderr, "FSCK ERROR: unsorted or overlapping free slot %zu\n", i);
                    errors++;
                }
                for (uint64_t b = 0; b < free_list[i].block_count; b++) {
                    uint64_t blk = free_list[i].start_block + b;
                    if (blk >= di.total_blocks) {
                        fprintf(stderr, "FSCK ERROR: free range exceeds total_blocks\n");
                        errors++;
                        break;
                    }
                    if (owner_map[blk] != 0) {
                        fprintf(stderr, "FSCK ERROR: block %llu marked BOTH used and free!\n",
                                (unsigned long long)blk);
                        errors++;
                    }
                    owner_map[blk] = 3;
                }
                prev_end = free_list[i].start_block + free_list[i].block_count;
            }
        }

        uint64_t leaked = 0;
        for (uint64_t b = 0; b < di.total_blocks; b++) {
            if (owner_map[b] == 0) leaked++;
        }
        if (leaked > 0) {
            fprintf(stderr, "FSCK WARNING: %llu leaked/unaccounted blocks\n",
                    (unsigned long long)leaked);
            errors++;
        }

        free(owner_map);
        if (errors == 0) {
            printf("\nVERIFY OK: 0 errors, 0 leaked blocks.\n");
        } else {
            printf("\nVERIFY FAILED: %d issue(s) found.\n", errors);
        }
    }

    fclose(fp);
    return (errors == 0) ? 0 : 1;
}

static void print_usage(const char *prog) {
    fprintf(stderr,
            "Usage:\n"
            "  Format:  %s --img <disk.img> --blocks <4k_blocks> [--offset <bytes>] [--label <name>] [--pack <dir>]\n"
            "  Inspect: %s --img <disk.img> [--offset <bytes>] [--list] [--verify]\n",
            prog, prog);
}

int main(int argc, char **argv) {
    const char *img_path  = NULL;
    const char *label     = "WindogeOS";
    const char *pack_dir  = NULL;
    uint64_t part_offset  = 0;
    uint64_t total_blocks = 0;
    int do_list           = 0;
    int do_verify         = 0;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--img") == 0 && i + 1 < argc) img_path = argv[++i];
        else if (strcmp(argv[i], "--offset") == 0 && i + 1 < argc) part_offset = strtoull(argv[++i], NULL, 0);
        else if (strcmp(argv[i], "--blocks") == 0 && i + 1 < argc) total_blocks = strtoull(argv[++i], NULL, 0);
        else if (strcmp(argv[i], "--label") == 0 && i + 1 < argc) label = argv[++i];
        else if (strcmp(argv[i], "--pack") == 0 && i + 1 < argc) pack_dir = argv[++i];
        else if (strcmp(argv[i], "--list") == 0) do_list = 1;
        else if (strcmp(argv[i], "--verify") == 0) do_verify = 1;
        else {
            print_usage(argv[0]);
            return 1;
        }
    }

    if (!img_path) {
        print_usage(argv[0]);
        return 1;
    }

    if (do_list || do_verify) {
        return cmd_list_or_verify(img_path, part_offset, do_list, do_verify);
    }

    if (total_blocks < 4) {
        print_usage(argv[0]);
        return 1;
    }

    FILE *fp = fopen(img_path, "r+b");
    if (!fp) {
        fp = fopen(img_path, "w+b");
        if (!fp) {
            perror(img_path);
            return 1;
        }
        if (fseeko(fp, (off_t)(part_offset + total_blocks * DOGEFS_BLOCK_SIZE - 1), SEEK_SET) == 0) {
            fwrite("", 1, 1, fp);
        }
    }

    img_ctx_t ctx = {
        .fp           = fp,
        .part_offset  = part_offset,
        .total_blocks = total_blocks,
        .next_free    = 3,
    };

    init_dir_block(&ctx, 2);

    if (pack_dir) {
        printf("Packing '%s' into dogeFS...\n", pack_dir);
        pack_host_dir(&ctx, 2, pack_dir);
    }

    uint8_t blk[DOGEFS_BLOCK_SIZE];
    memset(blk, 0, DOGEFS_BLOCK_SIZE);
    free_block_entry *free_list = (free_block_entry *)blk;
    free_list[0].start_block = ctx.next_free;
    free_list[0].block_count = ctx.total_blocks - ctx.next_free;
    write_block(&ctx, 1, blk);

    memset(blk, 0, DOGEFS_BLOCK_SIZE);
    drive_information *di = (drive_information *)blk;
    memcpy(di->magic, DOGEFS_MAGIC, 12);
    di->block_size          = DOGEFS_BLOCK_SIZE;
    di->total_blocks        = ctx.total_blocks;
    di->free_tracking_block = 1;
    di->root_block          = 2;
    di->next_free_block     = ctx.next_free;
    strncpy(di->drive_name, label, 15);
    di->drive_name[15] = '\0';
    write_block(&ctx, 0, blk);

    fclose(fp);
    printf("Formatted dogeFS '%s': %llu blocks (%llu free @ block %llu)\n",
           label,
           (unsigned long long)ctx.total_blocks,
           (unsigned long long)(ctx.total_blocks - ctx.next_free),
           (unsigned long long)ctx.next_free);
    return 0;
}
