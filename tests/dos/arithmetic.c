int __int21(int ax, int bx, int cx, int dx);
#define OUT(c) __int21(0x0200, 0, 0, (c))
void putch(int c) { OUT(c); }
void puts(char *s) { while (*s) { putch(*s); s = s + 1; } }
void putu(unsigned v) {
  char d[8]; int at;
  if (v == 0) { putch('0'); return; }
  at = 0;
  while (v) { d[at] = (char)('0' + v % 10); v = v / 10; at = at + 1; }
  while (at > 0) { at = at - 1; putch(d[at]); }
}
int fib(int n) { if (n < 2) return n; return fib(n - 1) + fib(n - 2); }
struct point { int x; int y; };
struct point origin;
int total(int *values, int count) {
  int sum; int i; sum = 0;
  for (i = 0; i < count; i = i + 1) sum = sum + values[i];
  return sum;
}
int main(void) {
  int numbers[4]; int i;
  puts("A"); putu(fib(10));
  puts("B"); putu(1000 / 8 + 3 * 4);
  origin.x = 20; origin.y = 22;
  puts("C"); putu(origin.x + origin.y);
  for (i = 0; i < 4; i = i + 1) numbers[i] = (i + 1) * 10;
  puts("D"); putu(total(numbers, 4));
  puts("E");
  switch (numbers[1]) { case 10: putu(1); break; case 20: putu(2); break; default: putu(9); }
#ifdef __DOS__
  puts("F");
#endif
  return 0;
}
