/*
 * COMP 321 Project 4: Checkpointing
 *
 * <Cindy Nguyen (cn32)>
 */

#define _GNU_SOURCE // Enable the use of RTLD_NEXT

#include <sys/param.h>
#include <sys/mman.h>
#include <sys/time.h>
#include <sys/ucontext.h>

#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <ucontext.h>
#include <unistd.h>

///DEBUG
#include <stdio.h>

#include "checkpoint.h"
#include "checkpoint_internal.h"
#include "mm.h"
#include "rio.h"
#include "sio.h"

#define MAXLINE	    8192
#define MAXFILENAME 4096

/**
 * ENVIRONMENT VARIABLES
 *
 * CKPT_DEBUG: If set, print debug information, the value can be used for
 *   whatever purpose you would like.
 * CKPT_PERIOD: The interval between checkpoints (in seconds). If 0 or not set,
 *   checkpointing is only on demand.
 * CKPT_PREFIX: The prefix for all of the checkpoint files.
 * CKPT_RESTART: If set, restore the program from the checkpoint. The value is
 *   ignored.
 */

// A memory range in the address space of the process.
struct range {
	uintptr_t start;
	uintptr_t end;
	uint32_t crc32;
	bool write_protect;
};

// A doubly linked list of ranges
struct range_list {
	struct range	   range; // The range represented by this entry
	struct range_list *prev;  // The prev entry in the list
	struct range_list *next;  // The next entry in the list
};

// The info parsed from a line about a range
struct parsed_range {
	struct range range; // The range from that line
	bool  writable;     // Whether that range is writable
	bool  library;	    // Whether the range is a part of this library
	bool  heap;	    // Whether this range is on the heap
	bool  stack;
};

struct file_info {
	char  name[MAXFILENAME]; // The name of the file
	int   flags;		 // The flags they used to open it
	int   fd;		 // The file descriptor it corresponds to
	off_t offset;		 // The current offset in the file
};

struct file_list {
	struct file_info *file;
	struct file_list *next;
	struct file_list *prev;
};

enum ckpt_state {
	STATE_APPLICATION = 0,
	STATE_INITIALIZING,
	STATE_CHECKPOINTING,
	STATE_RESTARTING
};

// The global state for this library
struct checkpoint_state {
	int	   state;
	long	   page_size; // The size of a page on this system
	struct range alt_stack;
	uintptr_t  tls_addr;
	struct range tls;
	bool	   debug;
	int	   period; // The period between checkpoints
	char	  *prefix; // The prefix for the checkpoint files
	uint64_t   epoch;  // The current epoch of the checkpointing system
	uintptr_t  brk;
	uintptr_t  stack;
	struct range_list all_ranges; // All ranges being tracked
	struct range_list old_ranges;
	struct range_list updated_ranges; // The ranges which have been
					  // edited since last checkpoint
	struct file_list files; // The files which the user's program has opened
	ucontext_t checkpointer_uctx;
	ucontext_t restore_uctx;
	ucontext_t caller_uctx;
};

// The header info in the checkpoint map file
struct checkpoint_header {
	int	    period;	// The period between checkpoints
	uint64_t    epoch;	// The current epoch of the checkpointing system
	uintptr_t   brk;	// The current brk of the program
	uintptr_t   stack;	// The current stack of the program
	int         range_cnt;	// The number of active ranges
	int         file_cnt;	// The number of open files
	int         maxfd;	// The maximum file descriptor in use
	ucontext_t  uctx;	// The application context
};

// A modified memory range in the checkpoint data file.
struct modified_range {
	uintptr_t start;
	uintptr_t end;
	uint32_t crc32;
	bool write_protect;
	uint8_t data[];	// Data in this range
};

// Helper Functions:
static void *checkpoint_processor(struct parsed_range parsed, void *arg);
static void  checkpointer(void);
static int   internal_checkpoint(ucontext_t *ucp);
static void *init_processor(struct parsed_range parsed, void *arg);
static void *process_procmaps(void *(*processor)(struct parsed_range parsed,
    void *arg), void *arg);
static void  restore_state(void);

// Signal Handlers:
static void handle_sigsegv(int sig, siginfo_t *info, void *ucontext);
static void handle_timer(int sig, siginfo_t *info, void *ucontext);

// Range List Functions:
static void range_list_copy(struct range_list *to, struct range_list *from);
static void range_list_init(struct range_list *list);
static void range_list_insert(struct range_list *list, struct range range);
static void range_list_insert_tail(struct range range, struct range_list *next);
static bool range_list_intersects(struct range_list *list, struct range range,
    struct range *intersection);
static void range_list_move(struct range_list *to, struct range_list *from);
///static void range_list_print(struct range_list *list);
static void range_list_remove(struct range_list *range);

// File List Functions:
static void file_list_fill(struct file_list *files, int *file_cnt, int *maxfd);
static void file_list_init(struct file_list *list);
static void file_list_insert_tail(struct file_info *file, struct file_list *list);
///static void file_list_print(struct file_list *list);
static void file_list_remove(struct file_list *file);

// Dynamic symbol lookup:
void ckpt_lookup_symbol(void **addrp, const char *symbol);

// Global State:
struct checkpoint_state *state; // Global pointer to the shared state - read
				// only after first allocated

static sigset_t SIGPROF_set;
///static sigset_t SIGSEGV_set;

// Pointer to the open, close, and lseek system calls:
static int (*openp)(const char *pathname, int flags, mode_t mode);
static int (*closep)(int fd);
static off_t (*lseekp)(int fd, off_t offset, int whence);

/**
 * The following CRC32 implementation was obtained from Stephan Brumme's web
 * site: https://create.stephan-brumme.com/crc32/
 *
 * It may be used under the zlib license:
 * https://en.wikipedia.org/wiki/Zlib_License
 */
const uint32_t Polynomial = 0xEDB88320;

uint32_t
crc32_bitwise(const void *data, size_t length, uint32_t previousCrc32)
{
	uint32_t       crc = ~previousCrc32;
	unsigned char *current = (unsigned char *)data;
	while (length--) {
		crc ^= *current++;
		for (unsigned int j = 0; j < 8; j++)
			crc = (crc >> 1) ^ (-(int)(crc & 1) & Polynomial);
	}
	return ~crc; // same as crc ^ 0xFFFFFFFF
}

void
delay(void)
{
	static volatile int counter = 0;

	sio_puts("Starting delay\n");

	for (volatile int i = 0; i < 100000000; i++)
		counter += i;

	sio_puts("Delay complete\n");
}

/**
 * @brief initializes the checkpointing library
 *
 * This is automatically called before the main function is executed due to the
 * __attribute__((constructor)) attrribute. If the `RESTART_FILE` environment
 * variable is set, it restores the program to the state provided in the restart
 * file. If it is not set, it initializes all the structures required for
 * checkpointing the program.
 *
 * If any of the steps fail, this function will call sio_error to terminate the
 * program with an error message.
 */
__attribute__((constructor)) static void
initialize_checkpointer(void)
{
	ckpt_lookup_symbol((void *)&openp, "open");
	ckpt_lookup_symbol((void *)&closep, "close");
	ckpt_lookup_symbol((void *)&lseekp, "lseek");

	if (mm_init() != 0)
		sio_error("mm_init");

	state = mm_malloc(sizeof(struct checkpoint_state));
	if (state == NULL)
		sio_error("mm_malloc");
	state->state = STATE_INITIALIZING;

	/*
	 * Initialize the state that is derived from environment variables.
	 */
	state->debug = getenv("CKPT_DEBUG") != NULL;
	state->period = 0;
	const char *period = getenv("CKPT_PERIOD");
	if (period != NULL) {
		state->period = atoi(period);
		if (state->period < 0)
			sio_error("Invalid CKPT_PERIOD");
	}
	const char *prefix = getenv("CKPT_PREFIX");
	if (prefix == NULL)
		sio_error("CKPT_PREFIX not set");
	state->prefix = mm_malloc(strlen(prefix) + 1);
	if (state->prefix == NULL)
		sio_error("mm_malloc");
	strcpy(state->prefix, prefix);

	state->page_size = sysconf(_SC_PAGE_SIZE);
	if (state->page_size == -1)
		sio_error("sysconf");

	/* 
	 * Insert code here to create and initialize state->alt_stack.
	 *
	 * The alt stack should be allocated with mmap() and should be at least
	 * SIGSTKSZ bytes in size and a multiple of the system's page size.
	 * 
	 * The alt stack should not be write protected as it is used by the
	 * library.
	 */
	int size = SIGSTKSZ;
	if (size % state->page_size != 0)
		size = ((size / state->page_size) + 1) * state->page_size;
	/// void *ptr = mmap((void *)state->alt_stack.start, size, PROT_READ | PROT_WRITE, MAP_PRIVATE, -1, 0); //alt_stack is not write protected so set prot = PROT_READ???
	void *ptr = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_ANONYMOUS | MAP_PRIVATE, -1, 0);
	if (ptr == MAP_FAILED) {
		///printf("errno %d\n", errno);
		sio_error("mmap");
	}
	state->alt_stack.start = (uintptr_t)ptr;
	state->alt_stack.end = state->alt_stack.start + size;
	state->alt_stack.crc32 = 0;
	///state->alt_stack.crc32 = crc32_bitwise((void *)state->alt_stack.start, size, 0);
	state->alt_stack.write_protect = false;

	asm volatile ("mov %%fs:0, %0" : "=r" (state->tls_addr));
	state->epoch = 0;

	/*
	 * init_processor initializes state->stack, and state->brk is set on
	 * each checkpoint.  Neither needs to be initialized here.
	 */
	range_list_init(&state->all_ranges);
	range_list_init(&state->old_ranges);
	range_list_init(&state->updated_ranges);
	file_list_init(&state->files);

	/*
	 * Insert code here to create and initialize the
	 * state->checkpointer_uctx.
	 *
	 * The stack can be created using mm_malloc() and should be at least
	 * SIGSTKSZ bytes in size.
	 *
	 * SIGPROF should be blocked when this context is running, and the
	 * context should run the checkpointer function.
	 */
	// Initialize the SIGPROF signal set.
	if (sigemptyset(&SIGPROF_set) == -1)
		sio_error("sigempty");
	if (sigaddset(&SIGPROF_set, SIGPROF) == -1)
		sio_error("sigaddset");
	///sigprocmask???
	// sigprocmask(SIG_BLOCK, &SIGPROF_set, NULL); // Block SIGPROF before creating the context

	/// // Initialize the SIGSEGV signal set.
	///if (sigemptyset(&SIGSEGV_set) == -1)
	///	sio_error("sigempty");
	///if (sigaddset(&SIGSEGV_set, SIGSEGV) == -1)
	///	sio_error("sigaddset");
	
	// Initialize state->checkpointer_uctx.
	if (getcontext(&state->checkpointer_uctx) < 0)
		sio_error("getcontext");
	state->checkpointer_uctx.uc_stack.ss_sp = mm_malloc(SIGSTKSZ);
	if (state->checkpointer_uctx.uc_stack.ss_sp == NULL)
		sio_error("mm_malloc checkpointer_uctx stack");
	state->checkpointer_uctx.uc_stack.ss_size = SIGSTKSZ; ///uctx size???
	state->checkpointer_uctx.uc_link = NULL; ///&state->caller_uctx?
	state->checkpointer_uctx.uc_sigmask = SIGPROF_set;
	makecontext(&state->checkpointer_uctx, (void (*)())checkpointer, 0);

	process_procmaps(init_processor, NULL);

	/* 
	 * Insert code here to perform sigaltstack() to set the alternate stack
	 * for the signal handlers.
	 */
	stack_t alt_stack;
	alt_stack.ss_sp = (void *)state->alt_stack.start;
	alt_stack.ss_flags = 0;
	alt_stack.ss_size = state->alt_stack.end - state->alt_stack.start;
	sigaltstack(&alt_stack, NULL);

	/*
	 * Insert code here to set up the signal handlers for SIGSEGV and
	 * SIGPROF using sigaction().  The SIGSEGV handler should be set to
	 * handle_sigsegv and the SIGPROF handler should be set to handle_timer. 
	 *
	 * The SIGSEGV handler should have SIGPROF blocked.
	 */
	static struct sigaction seg;
	seg.sa_sigaction = handle_sigsegv;
	seg.sa_flags = SA_RESTART | SA_ONSTACK | SA_SIGINFO;
	seg.sa_mask = SIGPROF_set;
	if (sigaction(SIGSEGV, &seg, NULL) < 0)
		sio_error("sigaction error");
	
	static struct sigaction prof;
	prof.sa_sigaction = handle_timer;
	prof.sa_flags = SA_RESTART | SA_ONSTACK | SA_SIGINFO;
	if (sigemptyset(&prof.sa_mask) == -1)
		sio_error("sigempty");
	if (sigaction(SIGPROF, &prof, NULL) < 0)
		sio_error("sigaction error");

	
	bool restart = getenv("CKPT_RESTART") != NULL;
	if (restart) {
		/*
		 * Insert code here to create and initilize state->restore_uctx.
		 *
		 * The stack can be created using mm_malloc() and should be at
		 * least SIGSTKSZ bytes in size.
		 *
		 * SIGPROF should be blocked when this context is running, and
		 * the context should run the restore_state function. 
		 */

		// Initialize state->restore_uctx.
		if (getcontext(&state->restore_uctx) < 0)
			sio_error("getcontext");
		state->restore_uctx.uc_stack.ss_sp = mm_malloc(SIGSTKSZ);
		if (state->restore_uctx.uc_stack.ss_sp == NULL)
		sio_error("mm_malloc restore_uctx stack");
		state->restore_uctx.uc_stack.ss_size = SIGSTKSZ;
		state->restore_uctx.uc_link = NULL;
		state->restore_uctx.uc_sigmask = SIGPROF_set;
		makecontext(&state->restore_uctx, (void (*)())restore_state, 0);


		setcontext(&state->restore_uctx);
	} else if (state->period != 0) {
		const struct itimerval checkpoint_interval = {
			{ .tv_sec = state->period, .tv_usec = 0 },
			{ .tv_sec = state->period, .tv_usec = 0 }
		};

		if (setitimer(ITIMER_PROF, &checkpoint_interval, NULL) == -1)
			sio_error("setitimer");
	}

	state->state = STATE_APPLICATION;
}

/**
 * @brief Performs a manual checkpointing from the checkpointer context.
 */
static void
checkpointer(void)
{
	for (;;) {
		/*
		 * After the first iteration, we only arrive here via an
		 * exceptional return triggered by swapcontext() in
		 * checkpoint().
		 */
		if (internal_checkpoint(&state->caller_uctx) != 0)
			sio_error("checkpoint failed");
		if (swapcontext(&state->checkpointer_uctx,
		    &state->caller_uctx) == -1)
			sio_error("swapcontext");
	}
}

/**
 * @brief The manual checkpointing function.
 *
 * Saves the current program state to a checkpoint file when called manually
 * from an application.  Does nothing if periodic checkpoints are enabled.
 *
 * @return 0 on success, -1 if periodic checkpoints are enabled.
 */
int
checkpoint(void)
{
	sigset_t set, old_set;

	sio_puts("Manual checkpoint starting\n");

	// Do not checkpoint if periodic checkpoints are enabled.
	if (state->period != 0) {
		sio_puts("Manual checkpoint canceled: periodic checkpoints are enabled\n");
		return (-1);
	}

	/*
	 * Insert code here to block the appropriate signals. 
	 */
	// Initialize the SIGPROF signal set.
	if (sigemptyset(&set) == -1)
		sio_error("sigempty");
	if (sigaddset(&set, SIGPROF) == -1)
		sio_error("sigaddset");
	// Block SIGPROF set and save old signal set to old_set.
	if (sigprocmask(SIG_BLOCK, &set, &old_set) == -1)
		sio_error("sigprocmask");


    if (swapcontext(&state->caller_uctx, &state->checkpointer_uctx) == -1)
		sio_error("swapcontext");

	/*
	 * We can arrive here via either a normal return from getcontext() or
	 * an exceptional return triggered by setcontext() in restore_state().
	 */
    if (state->state == STATE_RESTARTING)
        state->state = STATE_APPLICATION;
	else
		sio_assert(state->state == STATE_APPLICATION);

	/*
	 * Insert code here to unblock the signals that were blocked before the
	 * checkpoint.
	 */
	// Restore the original signal mask.
	if (sigprocmask(SIG_SETMASK, &old_set, &set) == -1)
		sio_error("sigprocmask");


	sio_puts("Manual checkpoint complete\n");

	return (0);
}

/**
 * @brief Private helper to write the .map checkpoint file.
 *
 * Stores the checkpoint header and list of address space ranges in the map
 * file. This function either succeeds or exits the application with an error.
 *
 * @param prefix the prefix for the checkpoint files
 * @param epoch the current epoch of the checkpointing system
 * @param ucp the user's context when they want to checkpoint the application
 * @param all_ranges the list of all ranges in the address space
 */
static void
write_map_file(char *prefix, uint64_t epoch, ucontext_t *ucp,
    struct range_list *all_ranges, int file_cnt, int maxfd,
    struct file_list *files)
{
	// Map file name, 5 = length of ".map" + terminator.
	char *mapfilename = mm_malloc(strlen(prefix) + 5);
	if (mapfilename == NULL)
		sio_error("mm_malloc mapfilename");
	strcpy(mapfilename, prefix);
	strcat(mapfilename, ".map");

	int mapfd = openp(mapfilename, O_WRONLY | O_TRUNC | O_CREAT, 0600);
	if (mapfd == -1)
		sio_error("open mapfilename");

	mm_free(mapfilename);

	// Write the header into the map file.
	struct checkpoint_header header;

	header.period = state->period;
	header.epoch = epoch;
	header.brk = state->brk;
	header.stack = state->stack;
	memcpy(&header.uctx, ucp, sizeof(header.uctx));
	int range_cnt = 0;
	for (struct range_list *curr = all_ranges->next; curr != all_ranges;
	    curr = curr->next)
		range_cnt++;
	header.range_cnt = range_cnt;
	header.file_cnt = file_cnt;
	header.maxfd = maxfd;

	if (write(mapfd, &header, sizeof(header)) == -1)
		sio_error("write header");

	// Write the ranges into the map file.
	for (struct range_list *curr = all_ranges->next; curr != all_ranges;
	    curr = curr->next) {
		sio_assert((curr->range.start & (state->page_size - 1)) == 0);
		sio_assert((curr->range.end & (state->page_size - 1)) == 0);

		curr->range.crc32 = crc32_bitwise((void *)curr->range.start,
		    curr->range.end - curr->range.start, 0);
		if (write(mapfd, &curr->range, sizeof(struct range)) == -1)
			sio_error("write range");
	}

	// Write the file info into the map file.
	for (struct file_list *curr = files->next; curr != files;
	    curr = curr->next) {
		if (write(mapfd, curr->file, sizeof(struct file_info)) == -1)
			sio_error("write file");
	}

	closep(mapfd);
}

/**
 * @brief Private helper to write the .data.EPOCH checkpoint file.
 *
 * Stores all of the updated ranges in the data file.
 * This function either succeeds or exits the application with an error.
 *
 * @param prefix the prefix for the checkpoint files
 * @param epoch the current epoch of the checkpointing system
 * @param updated_ranges the list of updated ranges in the address space
 */
static void
write_data_file(char *prefix, uint64_t epoch, struct range_list *all_ranges,
    struct range_list *updated_ranges)
{
	/*
	 * Insert code here to write the data file for the checkpoint.
	 */
	(void)all_ranges;

	// ///BLOCK SIGSEGV???
	// sigset_t set, old_set;
	// // Initialize the SIGSEGV signal set.
	// if (sigemptyset(&set) == -1)
	// 	sio_error("sigempty");
	// if (sigaddset(&set, SIGSEGV) == -1)
	// 	sio_error("sigaddset");
	// // Block SIGSEGV set and save old signal set to old_set.
	// if (sigprocmask(SIG_BLOCK, &set, &old_set) == -1)
	// 	sio_error("sigprocmask");


	///To verify that an updated range is still allocated, check if it still exists in state->all_ranges.
	///Is this accounted for somewhere else???: 2 cases- The data files for (the 0th epoch) & (right after a restart) will contain all of the write-enabled data within the application.

	// Data file name, 27 = length of ".data." + longest length of epoch (20) + terminator.
	char *datafilename = mm_malloc(strlen(prefix) + 27);
	if (datafilename == NULL)
		sio_error("mm_malloc datafilename");
	strcpy(datafilename, prefix);
	strcat(datafilename, ".data.");
	sio_ultoa(epoch, datafilename + strlen(datafilename), 10);

	int datafd = openp(datafilename, O_WRONLY | O_TRUNC | O_CREAT, 0600); // 0600 = owner had read + write access.
	if (datafd == -1)
		sio_error("open datafilename");

	mm_free(datafilename);

	///DEBUG: UNBLOCK SIGSEGV???
	// sigset_t set, old_set;
	// if (sigemptyset(&set) == -1)
	// 	sio_error("sigempty");
	// if (sigaddset(&set, SIGSEGV) == -1)
	// 	sio_error("sigaddset");
	// sigprocmask(SIG_BLOCK, &set, &old_set); // Unblock SIGPROF after writing the data file.
	
	// Write the ranges into the map file.
	struct range_list *next;
	for (struct range_list *curr = updated_ranges->next; curr != updated_ranges;) {
		next = curr->next;

		struct range overlap;
	///for (struct range_list *curr = updated_ranges->next; curr != updated_ranges; curr = curr->next) {
		// Skip deallocated ranges by checking if it still exists in all_ranges.
		if (!range_list_intersects(all_ranges, curr->range, &overlap)) {
			range_list_remove(curr);
			mm_free(curr);
			curr = next;
			continue;
		}

		///OVERLAP WRITE NOT CURR->RANGE!!
		sio_assert((overlap.start & (state->page_size - 1)) == 0);
		sio_assert((overlap.end & (state->page_size - 1)) == 0);
		if ((overlap.end - overlap.start) % state->page_size != 0)
			sio_error("range is not a multiple of page size");

		// struct modified_range *range = (struct modified_range *)mm_malloc(sizeof(struct modified_range) + (curr->range.end - curr->range.start));
		// if (range == NULL)
		// 	sio_error("mm_malloc modified_range");

		struct range range;
		range.start = overlap.start;
		range.end = overlap.end;
		///range.crc32 = crc32_bitwise((void *)curr->range.start, curr->range.end - curr->range.start, 0);
		range.crc32 = overlap.crc32;
		range.write_protect = overlap.write_protect;
		
		// Copy the data from the memory range.
		/// uint8_t data[range.end - range.start]; 
		// memcpy(range.data, (void *)(curr->range.start), range.end - range.start);
		/// range.data = data; ///CHECK WHAT TO PUT INTO DATA FIELD???
		
		if (write(datafd, &range, sizeof(range)) == -1)
			sio_error("write range");

		if (write(datafd, (void *)(range.start), range.end - range.start) == -1)
			sio_error("write range");

		/// FIX!! RS doesnt write by page
		// for (char *dest = (char *)range.start;
		//     dest != (char *)range.end; dest += state->page_size) {

		// 	ssize_t bytes_read = write(datafd, dest, state->page_size);
		// 	if (bytes_read < 0)
		// 		sio_error("read buf");
		// 	if (bytes_read < (ssize_t)state->page_size)
		// 		sio_error("short read buf");
		// }

		// Remove current range_list from updated_ranges.
		if (overlap.end < curr->range.end) {
			curr->range.start = overlap.end;
		} else {
			range_list_remove(curr);
			mm_free(curr);
			curr = next;
		}		

	}

	closep(datafd);

	// ///DEBUG: Unblock SIGSEGV???
	// sigprocmask(SIG_SETMASK, &old_set, &set); // Restore the original signal mask.

}

/**
 * @brief Private helper that checkpoints the application.
 *
 * Copies the updated memory to a checkpoint file, as well as the input user
 * context.
 *
 * @param ucp the user's context when they want to checkpoint the application
 * @return 0 on success, the errno of the failing call on failure (or -1)
 */
static int
internal_checkpoint(ucontext_t *ucp)
{
	struct range_list *next, tmp;
	struct range	    overlap;

	sio_assert(state->state == STATE_APPLICATION);
	state->state = STATE_CHECKPOINTING;

	range_list_move(&state->old_ranges, &state->all_ranges);

	state->brk = (uintptr_t)sbrk(0);

	/*
	 * Build current range lists in state->all_ranges and
	 * state->updated_ranges.
	 */
	process_procmaps(checkpoint_processor, NULL); // Updates all ranges, adds new ranges to it if needed.

	/*
	 * The alt_stack and tls regions are not write-protected, so we must
	 * manually add them to the updated ranges list.
	 */
	range_list_insert(&state->updated_ranges, state->alt_stack);
	range_list_insert(&state->updated_ranges, state->tls);

	// Fill in file list.
	int file_cnt, maxfd;
	file_list_fill(&state->files, &file_cnt, &maxfd);

	// mprotect the updated range list.
	range_list_copy(&tmp, &state->updated_ranges);
	for (struct range_list *curr = tmp.next; curr != &tmp;) {
		next = curr->next;

		// Skip inactive ranges.
		if (!range_list_intersects(&state->all_ranges,
		    curr->range, &overlap)) {
			range_list_remove(curr);
			mm_free(curr);
			curr = next;
			continue;
		}

		if (overlap.write_protect) {
			/*
			 * Insert code here to mprotect the overlap memory
			 * region.
			 */
			if (mprotect((void *)overlap.start, (overlap.end - overlap.start), PROT_READ) == -1)
				sio_error("mprotect");

		}

		if (overlap.end < curr->range.end) {
			curr->range.start = overlap.end;
		} else {
			range_list_remove(curr);
			mm_free(curr);
			curr = next;
		}
	}

	write_data_file(state->prefix, state->epoch, &state->all_ranges,
	    &state->updated_ranges);

	write_map_file(state->prefix, state->epoch, ucp, &state->all_ranges,
	    file_cnt, maxfd, &state->files);

	sio_assert(state->updated_ranges.next == &state->updated_ranges);

	// Update the epoch.
	state->epoch++;
	state->state = STATE_APPLICATION;
	return (0);
}

/**
 * @brief Reads the .map checkpoint file.
 *
 * Restores the program state from the map file by reading the checkpoint header,
 * memory ranges, and file information. Updates the global state with the restored
 * values and reopens files as needed. Ensures that the memory ranges and file
 * descriptors are properly restored to their original state.
 *
 * @param prefix The prefix for the checkpoint files.
 */
static void
read_map_file(const char *prefix)
{
	/*
	 * Insert code here to read the map file from the checkpoint.
	 */

	// Map file name, 5 = length of ".map" + terminator.
	char *mapfilename = mm_malloc(strlen(prefix) + 5);
	if (mapfilename == NULL)
		sio_error("mm_malloc mapfilename");
	strcpy(mapfilename, prefix);
	strcat(mapfilename, ".map");

	int mapfd = openp(mapfilename, O_RDONLY, 0);
	if (mapfd == -1)
		sio_error("open mapfilename");

	mm_free(mapfilename);

	// range_list_init(&state->all_ranges);
	// range_list_init(&state->updated_ranges);
	// file_list_init(&state->files);

	/* Restores the program state from the map file by reading the checkpoint header,
 * memory ranges, and file information. Updates the global state with the restored
 * values and reopens files as needed. Ensures that the memory ranges and file
 * descriptors are properly restored to their original state.*/
	struct checkpoint_header header;
	if (read(mapfd, &header, sizeof(header)) != sizeof(header)) {
		sio_error("read header failed");
	}
	state->period = header.period;
	state->epoch = header.epoch;
	state->brk = header.brk;
	if (brk((void *)header.brk))
		sio_error("brk");
	state->stack = header.stack;
	///state->caller_uctx = header.uctx;
	memcpy(&state->caller_uctx, &header.uctx, sizeof(header.uctx));

	// Restore the entire application memory at the time of the checkpoint: Read and process each of the ranges from the map file.
	for (int i = 0; i < header.range_cnt; i++) {
		struct range range;

		ssize_t bytes_read = read(mapfd, &range, sizeof(range));
		if (bytes_read == -1)
			sio_error("read range");
		if (bytes_read == 0)
			break;
		if (bytes_read < (ssize_t)sizeof(range))
			sio_error("short read range");
	
		sio_assert((range.start & (state->page_size - 1)) == 0);
		sio_assert((range.end & (state->page_size - 1)) == 0);
		if ((range.end - range.start) % state->page_size != 0)
			sio_error("range is not a multiple of page size");

		///NEED CHECK WRITE_PROT???
		/// if (range.write_protect) {
			// if (mprotect((void *)range.start, (ssize_t)sizeof(range), PROT_READ) == -1) {
			// 	sio_error("mprotect read only");
			// }
		// }
		range_list_insert(&state->all_ranges, range);
		// if (range.write_protect)
		// 	range_list_insert(&state->updated_ranges, range);

	}

	/*
	* Note that you will need to use dup2(2) in order to get the
	* Files to be reopened with the same file descriptors they
	* had at the checkpoint.
	*/
	// Restore the files that were open at the time of the checkpoint, including the offset within those files.
	for (int i = 0; i < header.file_cnt; i++) {
		struct file_info *file = (struct file_info *)mm_malloc(sizeof(struct file_info));
		
		ssize_t bytes_read = read(mapfd, file, sizeof(struct file_info));
		if (bytes_read == -1)
			sio_error("read file");
		if (bytes_read == 0)
			break;
		if (bytes_read < (ssize_t)sizeof(file))
			sio_error("short read file");
	
		// Reopen the file with the same flags and offset.
		int fd = openp(file->name, file->flags | O_APPEND, 0); 
		if (fd == -1) {
			sio_error("open file");
		}
		// Special case: if file->fd = mapfd.
		if (file->fd == mapfd) {
			int newmapfd = dup(mapfd);
			if (newmapfd == -1) {
				sio_error("dup");
			}
			mapfd = newmapfd;
		}
		// Duplicate the file descriptor to the original one.
		if (dup2(fd, file->fd) == -1) {
			sio_error("dup2");	
		} 
		lseekp(file->fd, file->offset, SEEK_SET); // Set the offset to the saved value.
		///FTRUNCATE???
		if (file->flags & O_WRONLY) {
			if (ftruncate(file->fd, file->offset) != 0)
				sio_error("ftruncate");
		}
		file_list_insert_tail(file, &state->files);
		if (fd != file->fd)
			closep(fd);
	}

	closep(mapfd);


}

/**
 * @brief Reads the .data.EPOCH checkpoint file.
 *
 * Restores memory ranges from the data file by reading and processing each
 * range. Skips ranges that are fully shadowed by previously loaded ranges or
 * are not part of the currently allocated ranges. Ensures that memory pages are
 * properly mapped and protected before loading data into them.
 *
 * @param prefix The prefix for the checkpoint files.
 * @param epoch The epoch of the checkpointing system.
 * @param loaded_ranges The list of ranges that have already been loaded.
 */
static void
read_data_file(const char *prefix, uint64_t epoch,
    struct range_list *loaded_ranges)
{
	/*
	 * 27 = length of ".data." plus longest length of epoch (20) +
	 * terminator.
	 */
	char *datafilename = mm_malloc(strlen(prefix) + 27);
	if (datafilename == NULL)
		sio_error("mm_malloc datafilename");
	strcpy(datafilename, prefix);
	strcat(datafilename, ".data.");
	sio_ultoa(epoch, datafilename + strlen(datafilename), 10);

	int datafd = openp(datafilename, O_RDONLY, 0);
	if (datafd == -1)
		sio_error("open failed on data file");

	mm_free(datafilename);

	/*
	 * Read and process each of the ranges from the data file.
	 */
	for (;;) {
		struct range overlap, page, range;

		ssize_t bytes_read = read(datafd, &range, sizeof(range));
		if (bytes_read == -1)
			sio_error("read range");
		if (bytes_read == 0)
			break;
		if (bytes_read < (ssize_t)sizeof(range))
			sio_error("short read range");
	
		sio_assert((range.start & (state->page_size - 1)) == 0);
		sio_assert((range.end & (state->page_size - 1)) == 0);

		if ((range.end - range.start) % state->page_size != 0)
			sio_error("range is not a multiple of page size");

		/*
		 * Skip the current range if either (1) it is entirely
		 * shadowed by one or more previously loaded ranges or (2) no
		 * part of it is still an allocated range.
		 *
		 * This is purely an optimization.  We could, instead, fall
		 * thru to the below loop that checks each page in the current
		 * range.
		 */
		if ((range_list_intersects(loaded_ranges, range, &overlap) &&
		    overlap.start == range.start && overlap.end == range.end) ||
		    !range_list_intersects(&state->all_ranges, range, NULL)) {
			if (lseekp(datafd, range.end - range.start, SEEK_CUR) ==
			    -1) {
				sio_error("lseek");
			}
			continue;
		}

		/*
		 * At least one page within the current range needs to be
		 * loaded.
		 */
		for (char *dest = (char *)range.start;
		    dest != (char *)range.end; dest += state->page_size) {
			page.start = (uintptr_t)dest;
			page.end = (uintptr_t)dest + state->page_size;

			/*
			 * Skip the current page if either (1) it is shadowed
			 * by one of the previously loaded ranges or (2) it is
			 * not within a currently allocated range.
			 */
			if (range_list_intersects(loaded_ranges, page, NULL) ||
			    !range_list_intersects(&state->all_ranges, page,
			    NULL)) {
				if (lseekp(datafd, state->page_size,
				    SEEK_CUR) == -1)
					sio_error("lseek");
				continue;
			}

			/*
			 * If the current page does not fall within the
			 * current heap or current stack regions, then check
			 * if it was allocated with write access or upgraded
			 * to write access enabled after main() started.
			 */
			if (page.start >= state->brk &&
			    page.end <= state->stack &&
			    !range_list_intersects(&state->old_ranges, page,
			    NULL)) {
				if (mprotect((void *)page.start,
				    state->page_size,
				    PROT_READ | PROT_WRITE) == -1) {
					void *ptr = mmap((void *)page.start,
					    state->page_size,
					    PROT_READ | PROT_WRITE,
					    MAP_FIXED | MAP_ANONYMOUS |
					    MAP_PRIVATE, -1, 0);
					if (ptr == MAP_FAILED)
						sio_error("MAP_FIXED failed");
				}
			}

			bytes_read = read(datafd, dest, state->page_size);
			if (bytes_read < 0)
				sio_error("read buf");
			if (bytes_read < (ssize_t)state->page_size)
				sio_error("short read buf");

			range_list_insert(loaded_ranges, page);
		}
	}

	closep(datafd);
}

/**
 * @brief restores the state of the program described in the restart_env file.
 *
 * Opens the file, reads the header and context from it, then copies the entries
 * in the file into the correct memory locations. Restores the context after
 * having copied all of the memory in, after which the user's program continues
 * as having started from the checkpoint.
 *
 * @param restart_env a string with the name of the file to restore a checkpoint
 * from.
 */
static void
restore_state(void)
{
	struct range_list loaded_ranges;

	sio_assert(state->state == STATE_INITIALIZING);
	state->state = STATE_RESTARTING;

	range_list_move(&state->old_ranges, &state->all_ranges);

	read_map_file(state->prefix);

	/*
	 * The following loop relies upon integer overflow being defined
	 * behavior.
	 */
	range_list_init(&loaded_ranges);
	for (uint64_t epoch = state->epoch; epoch <= state->epoch; epoch--)
		read_data_file(state->prefix, epoch, &loaded_ranges);

	for (struct range_list *curr = state->all_ranges.next;
	    curr != &state->all_ranges; curr = curr->next) {
		if (!curr->range.write_protect)
			continue;

		uint32_t crc32 = 0; // Placeholder for CRC32 calculation
		/*
		 * Insert code here to calculate the CRC32 bitwise of the
		 * current range and store it in crc32 to compare against
		 * the stored value.
		 */
		crc32 = crc32_bitwise((void *)curr->range.start, curr->range.end - curr->range.start, 0);

		sio_assert(crc32 == curr->range.crc32);
	}

	// Move to the next epoch.
	state->epoch++;

	if (state->period != 0) {
		/*
		 * Insert code here to set the timer for periodic checkpoints. 
		 */
		const struct itimerval checkpoint_interval = {
			{ .tv_sec = state->period, .tv_usec = 0 },
			{ .tv_sec = state->period, .tv_usec = 0 }
		};

		if (setitimer(ITIMER_PROF, &checkpoint_interval, NULL) == -1)
			sio_error("setitimer");

	}

	state->caller_uctx.uc_mcontext.fpregs =
	    &state->caller_uctx.__fpregs_mem;
	setcontext(&state->caller_uctx);
}

/**
 * @brief parses a line from proc/self/maps into the info we require from it.
 *
 * Parses the range described by the line, whether it is a range in our library,
 * whether it is an element of the heap, and if it is writable, and stores that
 * information in the returned `struct parsed_range` object.
 *
 * @param line a single line from the proc/self/maps file.
 * @return the range info parsed from the input line.
 */
static struct parsed_range
line_parser(char *line)
{
	char *save;
	char *library = strstr(line, "libcheckpoint.so");
	char *heap = strstr(line, "[heap]");
	char *stack = strstr(line, "[stack]");
	char *start = strtok_r(line, "-", &save);
	char *end = strtok_r(NULL, " ", &save);
	char *perms = strtok_r(NULL, " ", &save);

	struct parsed_range parsed;

	parsed.range.start = strtoul(start, NULL, 16);
	parsed.range.end = strtoul(end, NULL, 16);
	parsed.writable = perms[1] == 'w';
	parsed.library = library != NULL;
	parsed.heap = heap != NULL;
	parsed.stack = stack != NULL;

	return (parsed);
}

/**
 * @brief processes /proc/self/maps using the input function.
 *
 * This function uses purely system calls to read a /proc/self/maps line by
 * line, processes those lines into `struct parsed_range` objects and passes
 * them to the processor function. The provided arg is passed to the processor
 * function and the return value of the processor function is passed to the next
 * call. The final return value from the processor function is returned.
 *
 * @param processor a pointer to a function which takes a struct parsed_range
 * object which will be called on each line of /proc/self/maps
 * @param arg the initial argument to pass to the processor function
 * @return the value returned from the final call to the processor function,
 * or the original arg if no calls were made.
 */
static void *
process_procmaps(void *(*processor)(struct parsed_range parsed, void *arg),
    void *arg)
{
	int fd = openp("/proc/self/maps", O_RDONLY, 0);
	if (fd == -1)
		sio_error("open maps");

	struct rio *rp = mm_malloc(sizeof(struct rio));
	if (rp == NULL)
		sio_error("mm_malloc");

	rio_readinitb(rp, fd);

	char *line = mm_malloc(MAXLINE);
	if (line == NULL)
		sio_error("mm_malloc");

	int bytes_read = rio_readlineb(rp, line, MAXLINE);
	if (bytes_read == -1)
		sio_error("rio_readlineb");


	while (bytes_read != 0) {
		struct parsed_range parsed = line_parser(line);

		arg = processor(parsed, arg);

		bytes_read = rio_readlineb(rp, line, MAXLINE);
		if (bytes_read == -1)
			sio_error("rio_readlineb");
	}

	mm_free(rp);
	mm_free(line);
	closep(fd);
	return (arg);
}

/**
 * @brief processes a range at initialization
 *
 * If the range is a writable range not in our memory or our library, protects
 * it and adds it to our list.
 *
 * @param range a parsed_range object corresponding to a line from
 * procs/self/maps
 * @param arg unused
 * @return arg
 */
static void *
init_processor(struct parsed_range parsed, void *arg)
{
	// The alt_stack and tls regions are not write-protected, as they will
	// be added to the updated ranges in internal_checkpoint().
	if (parsed.writable && !parsed.library) {
		if (parsed.range.start < mm_end() && parsed.range.end > mm_start()) {
			// Contains the mm region
			if (parsed.range.start < mm_start()) {
				struct parsed_range pr1 = parsed;
				pr1.range.end = mm_start();
				arg = init_processor(pr1, arg);
			}
			if (parsed.range.end > mm_end()) {
				struct parsed_range pr2 = parsed;
				pr2.range.start = mm_end();
				arg = init_processor(pr2, arg);
			}
		} else if (parsed.range.start <= state->tls_addr && state->tls_addr < parsed.range.end) {
			// Contains TLS and does not contain the mm region
			state->tls = (struct range){ parsed.range.start, parsed.range.end, 0, false };			
			range_list_insert(&state->all_ranges, state->tls);
		} else {
			parsed.range.write_protect = !(parsed.range.start <= state->alt_stack.start && 
				parsed.range.end >= state->alt_stack.end);
			
			///DEBUG
			// printf("parsed.range = %p \n", &parsed.range);
			// printf("all_ranges = %p \n", &state->all_ranges);

			range_list_insert(&state->all_ranges, parsed.range);
		    if (parsed.range.write_protect)
				range_list_insert(&state->updated_ranges, parsed.range);	    
		}
	}

	if (parsed.stack) {
		state->stack = parsed.range.start;
	}

	return (arg);
}

/**
 * @brief processes a range at a checkpoint
 *
 * If the range corresponds to the start of the heap, stores that information,
 * and if it is a new range we add to the updated ranges list.
 *
 * @param range a parsed_range object corresponding to a line from
 * procs/self/maps
 * @param arg unused
 * @return arg
 */
static void *
checkpoint_processor(struct parsed_range parsed, void *arg)
{
	struct range overlap;

	if (range_list_intersects(&state->old_ranges, parsed.range, &overlap)) {
		/*
		 * write_protect will be inherited from the entry in old_ranges.
		 */
		range_list_insert(&state->all_ranges, overlap);
		if (overlap.end < parsed.range.end) {
			struct parsed_range pr = parsed;
			pr.range.start = overlap.end;
			arg = checkpoint_processor(pr, arg);
		}
	} else if (parsed.writable && !parsed.library &&
	    (parsed.range.start > mm_end() || parsed.range.end < mm_start())) {
		parsed.range.write_protect = true;
		range_list_insert(&state->all_ranges, parsed.range);
		range_list_insert(&state->updated_ranges, parsed.range);
	}
	if (parsed.stack && parsed.range.start < state->stack) {
		state->stack = parsed.range.start;
	}
	return (arg);
}

/**
 * @brief Handles a SIGSEGV signal.
 *
 * Restores write access to a protected memory range or terminates the
 * program for invalid accesses.
 *
 * @param sig The signal number.
 * @param info Signal information.
 * @param ucontext The user's context at the time of the signal.
 */
static void
handle_sigsegv(int sig, siginfo_t *info, void *ucontext)
{
	// Remove warnings for unused vars
	(void)sig;
	(void)ucontext;

	sio_assert(state->state == STATE_APPLICATION);
	state->state = STATE_CHECKPOINTING;

	/*
 	 * Insert code here to determine if the faulting address is within a
	 * range that is in the all_ranges list.  If it is, then call
	 * mprotect(2) to restore write access to the page and insert the
	 * page into the update_ranges list and return.
	 */
	struct range range;
	void *addr = info->si_addr;
	addr = (void *)((uintptr_t)(addr) & ~(state->page_size-1)); // Round down to start of page.
	range.start = (uintptr_t)addr;
	range.end = (uintptr_t)(addr) + state->page_size;
	range.crc32 = crc32_bitwise((void *)range.start, range.end - range.start, 0);
	range.write_protect = true;
	
	if (range_list_intersects(&state->all_ranges, range, NULL)) {
		sio_assert(info->si_code == SEGV_ACCERR);
		if (mprotect((void *)range.start, state->page_size, PROT_READ | PROT_WRITE) == -1)
			sio_error("mprotect");
		range_list_insert(&state->updated_ranges, range);
		state->state = STATE_APPLICATION;
		return;
	}
	
	/*
	 * Restore SIGSEGV to its default behavior so that a write access to
	 * either an invalid or (truly) read-only region generates a SIGSEGV
	 * signal.
	 */
	signal(SIGSEGV, SIG_DFL);
}

/**
 * @brief handles a SIGPROF signal by checkpointing with the provided context.
 *
 * @param sig the signal which triggered this handler, unused.
 * @param info information associated with the signal, unused.
 * @param ucontext the context of the user's program when the signal occurred.
 */
static void
handle_timer(int sig, siginfo_t *info, void *ucontext)
{
	(void)sig;
	(void)info;
	(void)ucontext;

	int saved_errno = errno;

	sio_puts("Starting periodic checkpoint\n");

	if (getcontext(&state->caller_uctx) == -1)
		sio_error("getcontext");

	/*
	 * We can arrive here via either a normal return from getcontext() or
	 * an exceptional return triggered by setcontext() in restore_state().
	 */
	if (state->state == STATE_RESTARTING)
		state->state = STATE_APPLICATION;
	else
		internal_checkpoint(&state->caller_uctx);

	sio_puts("Periodic checkpoint complete\n");

	errno = saved_errno;
}

/**
 * @brief Copies a range list.
 *
 * Creates a copy of the input range list.
 *
 * @param to The destination range list.
 * @param from The source range list.
 */
static void
range_list_copy(struct range_list *to, struct range_list *from)
{
	/* 
	 * Insert code here to copy the range list from the source to the
	 * destination.
	 */
	// Create a deep copy of the range_list "from" using mm_malloc().
	// to = (struct range_list *)mm_malloc(sizeof(struct range_list));
	// if (to == NULL)
	// 	sio_error("mm_malloc range_list_copy");
	range_list_init(to);

	for (struct range_list *curr = from->next; curr != from; curr = curr->next) {
		range_list_insert_tail(curr->range, to);
	}
	/// to->range = from->range;
	/// to->prev = from->prev;
	/// to->next = from->next;

}

/**
 * @brief Initializes a range list.
 *
 * Sets up an empty range list.
 *
 * @param list The range list to initialize.
 */
static void
range_list_init(struct range_list *list)
{
	/*
	 * Insert code here to initialize the range list.
	 */
	// Initialize the dummy head for circular doubly linked list.
	// list = (struct range_list *)mm_malloc(sizeof(struct range_list));
	// if (list == NULL)
	// 	sio_error("mm_malloc range_list_init");
	list->prev = list;
	list->next = list;
}

/**
 * @brief Inserts a range at the tail of a range list.
 *
 * @param range The range to insert.
 * @param where The range list to insert into.
 */
static void
range_list_insert_tail(struct range range, struct range_list *where)
{
	sio_assert(range.start != range.end);

	/*
	 * Insert code here to make range the predecessor of where.
	 */
	struct range_list *newrange = (struct range_list *)mm_malloc(sizeof(struct range_list));
	if (newrange == NULL)
		sio_error("mm_malloc range_list_insert_tail");
	newrange->range = range;

	struct range_list *tail = where->prev;
	tail->next = newrange;
	where->prev = newrange;
	newrange->prev = tail;
	newrange->next = where;
}

/**
 * @brief Checks if a range intersects with a range list.
 *
 * @param list The range list to check against.
 * @param intersection The intersection range, if any.
 * @param range The range to check.
 * @return True if there is an intersection, false otherwise.
 */
static bool
range_list_intersects(struct range_list *list, struct range range,
    struct range *intersection)
{
	sio_assert(range.start != range.end);

	for (struct range_list *curr = list->next; curr != list;
	    curr = curr->next) {
		if (range.start >= curr->range.end)
			continue;
		if (range.end <= curr->range.start)
			break;
		if (intersection != NULL) {
			intersection->start = MAX(range.start,
			    curr->range.start);
			intersection->end = MIN(range.end, curr->range.end);
			intersection->crc32 = 0;
			intersection->write_protect = curr->range.write_protect;
		}
		return (true);
	}
	return (false);
}

/**
 * @brief Moves all elements from one range list to another.
 *
 * @param to The destination range list.
 * @param from The source range list.
 */
static void
range_list_move(struct range_list *to, struct range_list *from)
{
	to->next = from->next;
	from->next->prev = to;
	to->prev = from->prev;
	from->prev->next = to;
	from->prev = from;
	from->next = from;
}

/**
 * @brief Removes a range from a range list.
 *
 * @param range The range to remove.
 */
static void
range_list_remove(struct range_list *range)
{
	/*
	 * Insert code here to remove the range from the list it is in.
	 */
	// if (range->prev != NULL && range->next != NULL) {
		// printf("range %p \n", range);
		// printf("range prev %p \n", range->prev);
		// printf("range prev next %p \n", range->prev->next);
		// printf("range next %p \n", range->next);
		(range->prev)->next = range->next;
		(range->next)->prev = range->prev;
		// range->prev = NULL;
		// range->next = NULL;
	// }
}

/**
 * @brief inserts a new range into a range list, returns the new list.
 *
 * @param list the list to insert the new range into
 * @param range the element to insert to the list
 * @return the range list with the new range added, NULL on failure
 */
static void
range_list_insert(struct range_list *list, struct range range)
{
	struct range_list *curr, *next;

	sio_assert(range.start != range.end);
	
	for (curr = list->next; curr != list; curr = curr->next) {
		
		///DEBUG
		// printf("curr = %p \n", curr); 
		// printf("curr->range = %p \n", &curr->range); 
		// printf("list = %p \n", list); 
		// printf("list->next = %p \n", list->next); 

		// printf("range.end = %ld \n", range.end); 
		// printf("curr->range.start = %ld \n", curr->range.start);
	

		if (range.end < curr->range.start)
			break;
		if (range.end == curr->range.start) {
			curr->range.start = range.start;
			return;
		}
		if (curr->range.end == range.start) {
			next = curr->next;
			if (next != list && range.end == next->range.start) {
				curr->range.end = next->range.end;
				range_list_remove(next);
				mm_free(next);
			} else
				curr->range.end = range.end;
			return;
		}
		sio_assert(curr->range.end < range.start);
	}
	range_list_insert_tail(range, curr);
}

///UNCOMMENT BELOW AFTER???
// /**
//  * @brief Prints the contents of a range list.
//  *
//  * @param list The range list to print.
//  */
// static void
// range_list_print(struct range_list *list)
// {
// 	long i = 0;
// 	for (struct range_list *curr = list->next; curr != list;
// 	    curr = curr->next) {
// 		sio_puts("Entry ");
// 		sio_putl(i++);
// 		sio_puts(": ");
// 		sio_puthex(curr->range.start);
// 		sio_puts("-");
// 		sio_puthex(curr->range.end);
// 		sio_puts("\n");
// 	}
// }

/**
 * @brief Initializes a file list.
 *
 * Sets up an empty file list.
 *
 * @param list The file list to initialize.
 */
static void
file_list_init(struct file_list *list)
{
	/*
	 * Insert code here to initialize the file list.
	 */
	// Initialize the dummy head for circular doubly linked list.
	// list = (struct file_list *)mm_malloc(sizeof(struct file_list));
	// if (list == NULL)
	// 	sio_error("mm_malloc file_list_init");
	// list->file = NULL;
	list->prev = list;
	list->next = list;
}

/**
 * @brief Inserts a file into the tail a file list.
 *
 * @param file The file to insert.
 * @param where The file list to insert into.
 */
static void
file_list_insert_tail(struct file_info *file, struct file_list *where)
{
	/*
	 * Insert code here to make file the predecessor of where.
	 */
	struct file_list *newfile = mm_malloc(sizeof(struct file_list));
	newfile->file = file;
	struct file_list *tail = where->prev;
	where->prev = newfile;
	tail->next = newfile;
	newfile->prev = tail;
	newfile->next = where;
}

/**
 * @brief Removes a file from a file list.
 *
 * @param file The file to remove.
 */
static void
file_list_remove(struct file_list *file)
{
	/*
	 * Insert code here to remove the file from the list it is in.
	 */
	if (file->prev != NULL && file->next != NULL) {
		(file->prev)->next = file->next;
		(file->next)->prev = file->prev;
		file->prev = NULL;
		file->next = NULL;
	}
}

/**
 * @brief Fills a file list with open files.
 *
 * Updates the file count and maximum file descriptor.
 *
 * @param files The file list to fill.
 * @param file_cnt Pointer to store the file count.
 * @param maxfd Pointer to store the maximum file descriptor.
 */
static void
file_list_fill(struct file_list *files, int *file_cnt, int *maxfd)
{
	*file_cnt = 0;
	*maxfd = -1;
	// Write the files to the map file
	for (struct file_list *curr = files->next; curr != files;) {
		struct file_list *next = curr->next;

		curr->file->offset = lseekp(curr->file->fd, 0, SEEK_CUR);
		if (curr->file->offset == (off_t)-1) {
			if (errno == EBADF) {
				file_list_remove(curr);
				mm_free(curr->file);
				mm_free(curr);
				curr = next;
				continue;
			} else {
				sio_error("lseek");
			}
		}

		if (curr->file->fd > *maxfd)
			*maxfd = curr->file->fd;
		(*file_cnt)++;
		curr = next;
	}
}

///UNCOMMENT BELOW AFTER???
// /**
//  * @brief Prints the contents of a file list.
//  *
//  * @param list The file list to print.
//  */
// static void
// file_list_print(struct file_list *list)
// {
// 	long i = 0;
// 	for (struct file_list *curr = list->next; curr != list;
// 	    curr = curr->next) {
// 		sio_puts("Entry ");
// 		sio_putl(i++);
// 		sio_puts(" - name: ");
// 		sio_puts(curr->file->name);
// 		sio_puts(", fd: ");
// 		sio_putl(curr->file->fd);
// 		sio_puts("\n");
// 	}
// }

/**
 * @brief Opens a file with checkpointing support.
 *
 * Tracks the file in the checkpointing system. Ensures that only allowed
 * flags (e.g., O_APPEND for writable files) are used.
 *
 * @param pathname The path to the file.
 * @param flags The flags for opening the file.
 * @param mode The mode for the file.
 * @return The file descriptor on success, or -1 on error.
 */
int
ckpt_internal_open(const char *pathname, int flags, mode_t mode)
{
	if ((flags & O_RDWR) || (flags & O_TMPFILE)) {
		sio_error("RDWR and TMPFILE not allowed");
		return (-1);
	}

	if ((flags & O_WRONLY) && !(flags & O_APPEND)) {
		sio_error("WR must only use APPEND");
		return (-1);
	}

	int file = openp(pathname, flags, mode);
	if (file == -1) {
		return (-1);
	}

	struct file_info *info = mm_malloc(sizeof(struct file_info));
	if (info == NULL) {
		sio_error("mm_malloc");
		return (-1);
	}

	info->fd = file;
	info->flags = flags;
	info->offset = 0;
	strcpy(info->name, pathname);

	file_list_insert_tail(info, &state->files);

	return (file);
}

/**
 * @brief Closes a file with checkpointing support.
 *
 * Removes the file from the checkpointing system and frees associated memory.
 *
 * @param fd The file descriptor to close.
 * @return 0 on success, or -1 on error.
 */
int
ckpt_internal_close(int fd)
{
	for (struct file_list *curr = state->files.next; curr != &state->files;
	    curr = curr->next) {
		if (curr->file->fd == fd) {
			file_list_remove(curr);
			mm_free(curr->file);
			mm_free(curr);
			break;
		}
	}

	return (closep(fd));
}

/**
 * @brief Seeks within a file with checkpointing support.
 *
 * Updates the file offset in the checkpointing system. Ensures that seeking
 * is not allowed in writable files.
 *
 * @param fd The file descriptor.
 * @param offset The offset to seek to.
 * @param whence The seek mode (e.g., SEEK_SET, SEEK_CUR, SEEK_END).
 * @return The new offset on success, or -1 on error.
 */
off_t
ckpt_internal_lseek(int fd, off_t offset, int whence)
{
	for (struct file_list *curr = state->files.next; curr != &state->files;
	    curr = curr->next) {
		if (curr->file->fd == fd) {
			if (curr->file->flags & O_WRONLY)
				sio_error("Cannot seek in writeable files");
			break;
		}
	}

	return (lseekp(fd, offset, whence));
}

/**
 * @brief Looks up the address of a symbol.
 *
 * Uses dynamic symbol lookup to find the address of a symbol.
 *
 * @param addrp Pointer to store the address of the symbol.
 * @param symbol The name of the symbol to look up.
 */
void
ckpt_lookup_symbol(void **addrp, const char *symbol)
{
	/*
	 * Insert code here to lookup the symbol.
	 */

	// If the address has not already been set, lookup the symbol address.
	if (*addrp == NULL) {
		// dlsym and dlerror used to look up and return the specified
		// symbol’s address.
		dlerror();
		*addrp = dlsym(RTLD_NEXT, symbol);
		char *error = dlerror();
		if (error != NULL) {
			sio_error(error);
		}
	}

}
