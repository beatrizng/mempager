#include <sys/mman.h>
#include <sys/types.h>
#include <unistd.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <pthread.h>

#include "pager.h"
#include "mmu.h"

/* Page size */
static size_t PAGESIZE = 0;

/* Global state */
static int nframes = 0;
static int nblocks = 0;

/* Mutex for thread safety */
static pthread_mutex_t pager_mutex = PTHREAD_MUTEX_INITIALIZER;

/* Frame management */
typedef struct {
    int free;              /* 1 if frame is free, 0 if allocated */
    pid_t pid;             /* Process using this frame (if allocated) */
    void *vaddr;           /* Virtual address mapped to this frame */
} frame_info_t;

static frame_info_t *frames = NULL;

/* Disk block management */
static int *disk_blocks = NULL;  /* 1 if block is free, 0 if allocated */

/* Page information */
typedef struct page_info {
    pid_t pid;
    void *vaddr;
    int disk_block;        /* Disk block assigned to this page (-1 if none) */
    int frame;             /* Physical frame (-1 if not resident) */
    int reference_bit;     /* For second chance algorithm */
    int was_resident;      /* 1 if page was ever resident (has data on disk) */
    struct page_info *next;
} page_info_t;

/* Per-process page list */
typedef struct {
    page_info_t *pages;
} process_info_t;

static process_info_t *processes = NULL;
static int max_processes = 0;

/* Clock hand for second chance algorithm */
static int clock_hand = 0;

/* Helper function to find a page */
static page_info_t *find_page(pid_t pid, void *vaddr) {
    if (pid < 0 || pid >= max_processes || processes[pid].pages == NULL) {
        return NULL;
    }
    
    page_info_t *page = processes[pid].pages;
    while (page != NULL) {
        if (page->vaddr == vaddr) {
            return page;
        }
        page = page->next;
    }
    return NULL;
}

/* Helper function to find first free frame */
static int find_free_frame(void) {
    for (int i = 0; i < nframes; i++) {
        if (frames[i].free) {
            return i;
        }
    }
    return -1;
}

/* Helper function to find first free disk block */
static int find_free_disk_block(void) {
    for (int i = 0; i < nblocks; i++) {
        if (disk_blocks[i]) {
            return i;
        }
    }
    return -1;
}

/* Helper function to evict a frame using second chance algorithm */
static int evict_frame(void) {
    int start = clock_hand;
    
    while (1) {
        if (!frames[clock_hand].free) {
            page_info_t *page = find_page(frames[clock_hand].pid, 
                                          frames[clock_hand].vaddr);
            
            if (page != NULL && page->reference_bit) {
                /* Give second chance: clear reference bit and remove permissions */
                page->reference_bit = 0;
                mmu_chprot(page->pid, page->vaddr, PROT_NONE);
                /* Next access will trigger fault and set reference bit again */
            } else {
                /* Evict this frame */
                int frame_to_evict = clock_hand;
                pid_t evict_pid = frames[frame_to_evict].pid;
                void *evict_vaddr = frames[frame_to_evict].vaddr;
                
                page_info_t *evict_page = find_page(evict_pid, evict_vaddr);
                if (evict_page != NULL) {
                    /* Save to disk if needed */
                    if (evict_page->disk_block >= 0) {
                        mmu_disk_write(frame_to_evict, evict_page->disk_block);
                    }
                    
                    /* Mark page as non-resident */
                    mmu_nonresident(evict_pid, evict_vaddr);
                    evict_page->frame = -1;
                }
                
                /* Free the frame */
                frames[frame_to_evict].free = 1;
                frames[frame_to_evict].pid = -1;
                frames[frame_to_evict].vaddr = NULL;
                
                clock_hand = (clock_hand + 1) % nframes;
                return frame_to_evict;
            }
        }
        
        clock_hand = (clock_hand + 1) % nframes;
        
        /* Safety check: if we've gone through all frames, evict current one */
        if (clock_hand == start) {
            int frame_to_evict = clock_hand;
            pid_t evict_pid = frames[frame_to_evict].pid;
            void *evict_vaddr = frames[frame_to_evict].vaddr;
            
            page_info_t *evict_page = find_page(evict_pid, evict_vaddr);
            if (evict_page != NULL) {
                if (evict_page->disk_block >= 0) {
                    mmu_disk_write(frame_to_evict, evict_page->disk_block);
                }
                mmu_nonresident(evict_pid, evict_vaddr);
                evict_page->frame = -1;
            }
            
            frames[frame_to_evict].free = 1;
            frames[frame_to_evict].pid = -1;
            frames[frame_to_evict].vaddr = NULL;
            
            clock_hand = (clock_hand + 1) % nframes;
            return frame_to_evict;
        }
    }
}

/* Helper function to allocate a frame for a page */
static int allocate_frame_for_page(page_info_t *page) {
    int frame = find_free_frame();
    
    if (frame < 0) {
        /* No free frames, need to evict */
        frame = evict_frame();
    }
    
    /* Check if page needs to be loaded from disk or zero filled */
    if (page->was_resident && page->disk_block >= 0) {
        /* Page was resident before and was paged out, load from disk */
        mmu_disk_read(page->disk_block, frame);
    } else {
        /* New page, zero fill */
        mmu_zero_fill(frame);
    }
    
    /* Map the page with read permission initially */
    mmu_resident(page->pid, page->vaddr, frame, PROT_READ);
    
    /* Update tracking */
    frames[frame].free = 0;
    frames[frame].pid = page->pid;
    frames[frame].vaddr = page->vaddr;
    page->frame = frame;
    page->reference_bit = 1;
    page->was_resident = 1;  /* Mark as having been resident */
    
    return frame;
}

void pager_init(int nframes_param, int nblocks_param) {
    pthread_mutex_lock(&pager_mutex);
    
    PAGESIZE = sysconf(_SC_PAGESIZE);
    nframes = nframes_param;
    nblocks = nblocks_param;
    
    /* Allocate frame array */
    frames = calloc(nframes, sizeof(frame_info_t));
    for (int i = 0; i < nframes; i++) {
        frames[i].free = 1;
        frames[i].pid = -1;
        frames[i].vaddr = NULL;
    }
    
    /* Allocate disk block array */
    disk_blocks = calloc(nblocks, sizeof(int));
    for (int i = 0; i < nblocks; i++) {
        disk_blocks[i] = 1;  /* 1 means free */
    }
    
    /* Initialize process tracking */
    max_processes = 1024;  /* Reasonable limit */
    processes = calloc(max_processes, sizeof(process_info_t));
    
    clock_hand = 0;
    
    pthread_mutex_unlock(&pager_mutex);
}

void pager_create(pid_t pid) {
    pthread_mutex_lock(&pager_mutex);
    
    if (pid >= max_processes) {
        /* Reallocate if needed */
        int old_max = max_processes;
        max_processes = pid + 1;
        processes = realloc(processes, max_processes * sizeof(process_info_t));
        memset(&processes[old_max], 0, 
               (max_processes - old_max) * sizeof(process_info_t));
    }
    
    processes[pid].pages = NULL;
    
    pthread_mutex_unlock(&pager_mutex);
}

void *pager_extend(pid_t pid) {
    pthread_mutex_lock(&pager_mutex);
    
    /* Find first free disk block */
    int disk_block = find_free_disk_block();
    if (disk_block < 0) {
        pthread_mutex_unlock(&pager_mutex);
        return NULL;  /* No disk blocks available */
    }
    
    /* Calculate virtual address */
    int page_count = 0;
    page_info_t *page = processes[pid].pages;
    while (page != NULL) {
        page_count++;
        page = page->next;
    }
    
    void *vaddr = (void *)(UVM_BASEADDR + page_count * PAGESIZE);
    
    /* Create new page info */
    page_info_t *new_page = malloc(sizeof(page_info_t));
    new_page->pid = pid;
    new_page->vaddr = vaddr;
    new_page->disk_block = disk_block;
    new_page->frame = -1;  /* Not resident yet */
    new_page->reference_bit = 0;
    new_page->was_resident = 0;  /* Never resident before */
    new_page->next = processes[pid].pages;
    processes[pid].pages = new_page;
    
    /* Mark disk block as used */
    disk_blocks[disk_block] = 0;
    
    pthread_mutex_unlock(&pager_mutex);
    
    return vaddr;
}

void pager_fault(pid_t pid, void *addr) {
    pthread_mutex_lock(&pager_mutex);
    
    /* Align address to page boundary */
    void *vaddr = (void *)((intptr_t)addr & ~(PAGESIZE - 1));
    
    page_info_t *page = find_page(pid, vaddr);
    if (page == NULL) {
        pthread_mutex_unlock(&pager_mutex);
        return;  /* Should not happen per spec */
    }
    
    /* Check if page is already resident */
    if (page->frame >= 0) {
        /* Page is resident - either permissions were removed for second chance,
         * or this is a write to a read-only page */
        page->reference_bit = 1;
        /* Upgrade to write permission */
        mmu_chprot(pid, vaddr, PROT_READ | PROT_WRITE);
        pthread_mutex_unlock(&pager_mutex);
        return;
    }
    
    /* Page is not resident, need to allocate frame */
    /* allocate_frame_for_page already sets PROT_READ */
    allocate_frame_for_page(page);
    
    /* If this is a write access, it will cause another fault to upgrade to PROT_WRITE */
    
    pthread_mutex_unlock(&pager_mutex);
}

int pager_syslog(pid_t pid, void *addr, size_t len) {
    pthread_mutex_lock(&pager_mutex);
    
    /* Check if address is in valid range */
    intptr_t addr_int = (intptr_t)addr;
    if (addr_int < UVM_BASEADDR || addr_int >= UVM_MAXADDR) {
        errno = EINVAL;
        pthread_mutex_unlock(&pager_mutex);
        return -1;
    }
    
    /* Check if all pages in range are allocated and make them resident */
    intptr_t start_addr = addr_int;
    intptr_t end_addr = addr_int + len - 1;
    intptr_t start_page = start_addr & ~(PAGESIZE - 1);
    intptr_t end_page = end_addr & ~(PAGESIZE - 1);
    
    for (intptr_t page_addr = start_page; page_addr <= end_page; page_addr += PAGESIZE) {
        void *page_vaddr = (void *)page_addr;
        page_info_t *page = find_page(pid, page_vaddr);
        
        if (page == NULL) {
            errno = EINVAL;
            pthread_mutex_unlock(&pager_mutex);
            return -1;
        }
        
        /* Make sure page is resident and accessible */
        if (page->frame < 0) {
            allocate_frame_for_page(page);
            mmu_chprot(pid, page_vaddr, PROT_READ);
        } else {
            /* Ensure read permission */
            mmu_chprot(pid, page_vaddr, PROT_READ);
        }
    }
    
    /* Copy data to temporary buffer and print */
    unsigned char *buf = malloc(len);
    if (buf == NULL) {
        pthread_mutex_unlock(&pager_mutex);
        return -1;
    }
    
    /* Copy from physical memory */
    for (size_t i = 0; i < len; i++) {
        intptr_t current_addr = addr_int + i;
        void *page_vaddr = (void *)(current_addr & ~(PAGESIZE - 1));
        page_info_t *page = find_page(pid, page_vaddr);
        
        if (page != NULL && page->frame >= 0) {
            intptr_t offset_in_page = current_addr - (intptr_t)page->vaddr;
            buf[i] = (unsigned char)pmem[page->frame * PAGESIZE + offset_in_page];
        } else {
            buf[i] = '0';  /* Should not happen */
        }
    }
    
    /* Print in hex format */
    for (size_t i = 0; i < len; i++) {
        printf("%02x", (unsigned)buf[i]);
    }
    printf("\n");
    
    free(buf);
    pthread_mutex_unlock(&pager_mutex);
    return 0;
}

void pager_destroy(pid_t pid) {
    pthread_mutex_lock(&pager_mutex);
    
    if (pid < 0 || pid >= max_processes) {
        pthread_mutex_unlock(&pager_mutex);
        return;
    }
    
    page_info_t *page = processes[pid].pages;
    while (page != NULL) {
        page_info_t *next = page->next;
        
        /* Free disk block */
        if (page->disk_block >= 0) {
            disk_blocks[page->disk_block] = 1;
        }
        
        /* Free frame (mark as free) */
        if (page->frame >= 0) {
            frames[page->frame].free = 1;
            frames[page->frame].pid = -1;
            frames[page->frame].vaddr = NULL;
        }
        
        free(page);
        page = next;
    }
    
    processes[pid].pages = NULL;
    
    pthread_mutex_unlock(&pager_mutex);
}

