#include <stdio.h>

int
main(void)
{
	char *ptr = (char *)0xdeadbeef;  // Invalid address
	*ptr = 'A';                      // Attempt to write to an unmapped address

	// This line won't be executed if the program crashes
	printf("Attempted to write to an unmapped address: %c\n", *ptr);
	return (0);
}	
