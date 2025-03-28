#include <stdio.h>

#include "checkpoint.h"

int
main()
{
	char *str = "Hello, World!";
	str[0] = 'h'; // Trying to modify a read-only segment

	// This line won't be executed if the program crashes
	printf("Modified string: %s\n", str);
	return 0;
}
