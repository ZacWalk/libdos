int __int21(int ax, int bx, int cx, int dx);
void putch(int c) { __int21(0x0200, 0, 0, c); }
void puts(char *s) { while (*s) { putch(*s); s = s + 1; } }
void putu(unsigned v) {
  char d[8]; int at;
  if (v == 0) { putch('0'); return; }
  at = 0;
  while (v) { d[at] = (char)('0' + v % 10); v = v / 10; at = at + 1; }
  while (at > 0) { at = at - 1; putch(d[at]); }
}
int failed; int counter; int numbers[4];
void expect(int ok, int id) { if (!ok) { failed = 1; puts("X"); putu(id); } }
int scale(int v, int f) { return (v * f) >> 2; }
int clamp(int v, int low, int high) {
  if (v < low) return low;
  if (v > high) return high;
  return v;
}
int consume(int n) { n = n + 1; n = n * 2; return n; }
long widen(int v) { return (long)v * 100000; }
int bump(void) { counter = counter + 1; return counter; }
int fib(int n) { if (n < 2) return n; return fib(n - 1) + fib(n - 2); }
int never_called(int a) { return a * 12345; }
void fill(int *p, int v) { p[0] = v; p[1] = v + 1; }
int main(void) {
  int i; long l;
  failed = 0; counter = 0;
  expect(scale(100, 3) == 75, 1);
  i = 7; expect(scale(i, 4) == 7, 2);
  expect(clamp(5, 0, 10) == 5 && clamp(-1, 0, 10) == 0 && clamp(99, 0, 10) == 10, 3);
  i = 4; expect(consume(i) == 10 && i == 4, 4);
  l = widen(3); expect(l == 300000, 5);
  expect(bump() == 1 && bump() == 2 && counter == 2, 6);
  expect(fib(10) == 55, 7);
  fill(numbers, 9); expect(numbers[0] == 9 && numbers[1] == 10, 8);
  i = 0;
  while (i < 3) { i = i + scale(4, 1); }
  expect(i == 3, 9);
  if (!failed) puts("OK");
  return 0;
}
