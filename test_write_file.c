#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "checkpoint.h"

int
main()
{
	int write_file = open("write_file_1.txt", O_WRONLY | O_APPEND | O_CREAT,
	    0777);

	char *buf1 = "before checkpoint\n";

	write(write_file, buf1, strlen(buf1));

	checkpoint();
	delay();

	char *buf2 = "after checkpoint";

	write(write_file, buf2, strlen(buf2));
}
