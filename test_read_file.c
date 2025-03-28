#include <fcntl.h>
#include <stdio.h>
#include <unistd.h>

#include "checkpoint.h"

int
main()
{
	char buf[20];
	int  file = open("test_file_1.txt", O_RDONLY, 0777);

	read(file, buf, 19);
	buf[19] = '\0';

	printf("%s", buf);

	checkpoint();
	delay();

	read(file, buf, 16);
	buf[16] = '\0';

	printf("%s\n", buf);
}
