#include <stdio.h>
#include <unistd.h>

#include "checkpoint.h"

#define JUNKSZ 1024

unsigned long fib(int n);

int
main(void)
{
	unsigned long fib_val = fib(50);
	printf("fib(50) = %lu\n", fib_val);
	return (0);
}

unsigned long
fib(int n)
{
	static unsigned long   counter;
	volatile unsigned long big_array[JUNKSZ];

	big_array[n % JUNKSZ] = n;
	big_array[counter % JUNKSZ] += counter;

	counter++;
	if ((counter % 1000000000L) == 0) {
		checkpoint();
	}

	if (n == 1 || n == 2)
		return (1);
	else
		return fib(n - 1) + fib(n - 2);
}