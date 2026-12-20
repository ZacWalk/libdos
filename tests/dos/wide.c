int __int21(int ax, int bx, int cx, int dx);
void putch(int c) { __int21(0x0200, 0, 0, c); }
void puts(char *s) { while (*s) { putch(*s); s = s + 1; } }
void putl(long v) {
  char d[12]; int at;
  if (v < 0) { putch('-'); v = -v; }
  if (v == 0) { putch('0'); return; }
  at = 0;
  while (v != 0) { d[at] = (char)('0' + (int)(v % 10)); v = v / 10; at = at + 1; }
  while (at > 0) { at = at - 1; putch(d[at]); }
}
long total;
int main(void) {
  long a; long b; unsigned long u; int i;
  a = 100000; b = 7;
  puts("A"); putl(a * b);
  puts("B"); putl(a / b);
  puts("C"); putl(a % b);
  puts("D"); putl(-a / b);
  puts("E"); putl(1L << 20);
  puts("F"); putl(a > 99999 ? 1 : 0);
  u = 2000000; u = u * 2000;
  puts("G"); putl((long)(u / 1000));
  total = 0;
  for (i = 0; i < 5; i = i + 1) total = total + 1000000;
  puts("H"); putl(total);
  puts("I"); putl((long)sizeof(long));
  return 0;
}
