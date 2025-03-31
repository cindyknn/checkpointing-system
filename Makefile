CC = gcc
CFLAGS = -O2 -Wall -Wextra -g

LIBNAME = checkpoint
LIB = lib$(LIBNAME).so
LIB_SRC = checkpoint.c mm.c sio.c rio.c file.c
LIB_OBJ = $(LIB_SRC:.c=.o)
TEST_SRC = test_heap.c test_fib.c test_fib2.c test_read_file.c test_write_file.c test_multi_file.c test_rle.c test_readonly_write.c test_unmapped_write.c
TEST_OBJ = $(TEST_SRC:.c=.o)
TEST_APPS = $(TEST_SRC:.c=)

TEST_APPS_REF = $(TEST_SRC:.c=_ref)
REFPATH = /clear/www/htdocs/comp321/assignments/checkpointing

all: lib tests testrefs

lib: $(LIB)
tests: $(TEST_APPS)
testrefs: $(TEST_APPS_REF)

.PHONY: format clean

$(LIB): $(LIB_OBJ)
	$(CC) -shared $^ -Wl,-z,now -o $@

$(LIB_OBJ): %.o: %.c checkpoint.h checkpoint_internal.h
	$(CC) $(CFLAGS) -fPIC -c $< -o $@

$(TEST_APPS): %: %.o $(LIB)
	$(CC) $< -L. -l$(LIBNAME) -Wl,-rpath='$$ORIGIN' -o $@

$(TEST_APPS_REF): %_ref: %.o $(REFPATH)/$(LIB)
	$(CC) $< -L$(REFPATH) -l$(LIBNAME) -Wl,-rpath=$(REFPATH) -o $@

$(TEST_OBJ): %.o: %.c checkpoint.h
	$(CC) $(CFLAGS) -c $< -o $@

run-periodic-%: test_%
	@echo "Running test_$* with CKPT_PERIOD=1"
	setarch --verbose --addr-no-randomize env CKPT_PREFIX=ckpt CKPT_PERIOD=1 CKPT_DEBUG= ./test_$*

run-manual-%: test_%
	@echo "Running test_$* without CKPT_PERIOD"
	setarch --verbose --addr-no-randomize env CKPT_PREFIX=ckpt CKPT_DEBUG= ./test_$*

restart-%: test_%
	@echo "Restarting test_$*"
	setarch --verbose --addr-no-randomize env CKPT_PREFIX=ckpt CKPT_RESTART= CKPT_DEBUG= ./test_$*

runref-periodic-%: test_%_ref
	@echo "Running test_$* with CKPT_PERIOD=1"
	setarch --verbose --addr-no-randomize env CKPT_PREFIX=ckpt CKPT_PERIOD=1 CKPT_DEBUG= ./test_$*_ref

runref-manual-%: test_%_ref
	@echo "Running test_$* without CKPT_PERIOD"
	setarch --verbose --addr-no-randomize env CKPT_PREFIX=ckpt CKPT_DEBUG= ./test_$*_ref

restartref-%: test_%_ref
	@echo "Restarting test_$*"
	setarch --verbose --addr-no-randomize env CKPT_PREFIX=ckpt CKPT_RESTART= CKPT_DEBUG= ./test_$*_ref

format:
	clang-format -i --style=file *.c *.h

clean:
	rm -f $(LIB) $(TEST_APPS) $(TEST_APPS_REF) data.rle write_file_1.txt write_file_2.txt *.o *~ core.* vgcore.* *.data* *.map
