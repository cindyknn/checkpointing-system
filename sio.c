#include <stdlib.h>
#include <string.h>

#include "sio.h"

/* Private Helper */
static void   sio_reverse(char s[]);

ssize_t
sio_puts(const char s[])
{
	return (write(STDOUT_FILENO, s, strlen(s)));
}

void
sio_error(const char s[])
{
	sio_puts(s);
	sio_puts("\n");
	abort();
}

ssize_t
sio_putl(long v)
{
	char s[128];

	sio_ltoa(v, s, 10);
	return (sio_puts(s));
}

ssize_t
sio_puthex(unsigned long v)
{
	char s[128];
	s[0] = '0';
	s[1] = 'x';

	sio_ultoa(v, s + 2, 16);
	return (sio_puts(s));
}

ssize_t
sio_labelhex(const char label[], unsigned long num)
{
	ssize_t rc, total = 0;

	rc = sio_puts(label);
	if (rc == -1)
		return (-1);

	total += rc;

	rc = sio_puts(": ");
	if (rc == -1)
		return (-1);

	total += rc;

	rc = sio_puthex(num);
	if (rc == -1)
		return (-1);

	total += rc;

	rc = sio_puts("\n");
	if (rc == -1)
		return (-1);

	total += rc;

	return (rc);
}

void
sio_ltoa(long v, char s[], int b)
{
	int c, i = 0;

	do
		s[i++] = (c = v % b) < 10 ? c + '0' : c - 10 + 'a';
	while ((v /= b) > 0);
	s[i] = '\0';
	sio_reverse(s);
}

void
sio_ultoa(unsigned long v, char s[], int b)
{
	int c, i = 0;

	do
		s[i++] = (c = v % b) < 10 ? c + '0' : c - 10 + 'a';
	while ((v /= b) > 0);
	s[i] = '\0';
	sio_reverse(s);
}

/*
 * Requires:
 *   "s" is a properly terminated string.
 *
 * Effects:
 *   Reverses a string (from K&R).  This function can be safely called by a
 *   signal handler.
 */
static void
sio_reverse(char s[])
{
	int c, i, j;

	for (i = 0, j = strlen(s) - 1; i < j; i++, j--) {
		c = s[i];
		s[i] = s[j];
		s[j] = c;
	}
}

void
__sio_assert(const char *expr_str, const char *func, const char *file, int line)
{
	sio_puts(file);
	sio_puts(":");
	sio_putl(line);
	sio_puts(": ");
	sio_puts(func);
	sio_puts(": Assertion `");
	sio_puts(expr_str);
	sio_puts("' failed.\n");
	abort();
}
