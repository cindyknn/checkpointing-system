#include <stdio.h>

#include "checkpoint.h"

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
	static unsigned long counter;

	counter++;
	if ((counter % 1000000000L) == 0)
		checkpoint();

	if (n == 1 || n == 2)
		return (1);
	else
		return fib(n - 1) + fib(n - 2);
}
