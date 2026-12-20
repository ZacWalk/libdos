/* The C library, dos/lib/libc.c, and the headers in dos/include: built with
   libc.c as a source of its own, and with ONE_SOURCE, which includes it here.
   The comment on each line is what it prints. Values whose order matters are
   worked out before the printf, since the order of evaluating its arguments is
   unspecified. */
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef ONE_SOURCE
#include <libc.c>
#endif

int main(void)
{
  char text[16];
  char *block;
  int length;
  long lowest;
  int first, second, third;
  FILE *file;
  size_t refused, moved;
  long at;
  strcpy(text, "abc");
  strcat(text, "def");
  printf("A%d %s|\n", (int)strlen(text), text);                         /* A6 abcdef| */
  printf("B%u %x %X %ld %c%%|\n", 65535u, 0xbeef, 0xbeef, -70000L, 'z'); /* B65535 beef BEEF -70000 z%| */
  length = snprintf(text, 4, "%s", "truncated");
  printf("C%d %s|\n", length, text);                                     /* C9 tru| */
  memmove(text + 1, text, 4);
  printf("D%s|\n", text);                                                /* Dttru| */
  printf("E%d %d|\n", atoi(" -42"), strcmp("a", "b") < 0);               /* E-42 1| */
  block = (char *)malloc(100);
  printf("F%d %d|\n", block != NULL, malloc(5000) == NULL);              /* F1 1| */
  lowest = atol("-2147483648");
  printf("G%ld %ld %lu|\n", LONG_MIN, lowest, ULONG_MAX);                /* G-2147483648 -2147483648 4294967295| */
  srand(1);
  first = rand();
  second = rand();
  third = rand();
  printf("H%d %d %d|\n", first, second, third);                          /* H16838 5758 10113| */
  file = fopen("CLIB.TXT", "w+");
  if (!file) return 1;
  refused = fwrite("QZ", 2, 0x8001u, file);
  moved = fwrite("abc", 1, 3, file);
  at = ftell(file);
  printf("I%u %u %ld|\n", refused, moved, at);                           /* I0 3 3| */
  fseek(file, 0L, SEEK_SET);
  refused = fread(text, 2, 0x8001u, file);
  moved = fread(text, 1, 8, file);
  text[moved] = 0;
  printf("J%u %u %s|\n", refused, moved, text);                          /* J0 3 abc| */
  fclose(file);
  printf("K%d %ld %d %ld|\n", abs(-42), labs(-70000L), abs(INT_MIN), labs(LONG_MIN));
  return 7;
}