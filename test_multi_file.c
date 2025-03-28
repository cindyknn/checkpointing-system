#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "checkpoint.h"

int
main()
{
	int write_file = open("write_file_2.txt", O_WRONLY | O_APPEND | O_CREAT,
	    0777);

	char buf[20];
	int  file = open("test_file_1.txt", O_RDONLY, 0777);

	read(file, buf, 19);
	buf[19] = '\0';

	write(write_file, buf, strlen(buf));

	checkpoint();
	delay();

	read(file, buf, 16);
	buf[16] = '\0';

	write(write_file, buf, strlen(buf));
}
