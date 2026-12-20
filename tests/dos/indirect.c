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
int twice(int n) { return n * 2; }
int square(int n) { return n * n; }
typedef int (*op_t)(int);
struct entry { int base; int (*run)(int); };
struct entry list[2];
op_t start[2] = { twice, square };
op_t table[2];
int apply(op_t f, int n) { return f(n); }
int main(void) {
  op_t f; int i; int sum;
  f = twice;
  puts("A"); putu(f(21));
  f = square;
  puts("B"); putu((*f)(7));
  puts("C"); putu(apply(twice, 100));
  table[0] = twice; table[1] = square;
  sum = 0;
  for (i = 0; i < 2; i = i + 1) sum = sum + table[i](5);
  puts("D"); putu(sum);
  list[0].base = 3; list[0].run = twice;
  list[1].base = 4; list[1].run = square;
  sum = 0;
  for (i = 0; i < 2; i = i + 1) sum = sum + list[i].run(list[i].base);
  puts("E"); putu(sum);
  puts("F"); putu(start[1](6));
  i = 0;
again:
  i = i + 1;
  if (i < 4) goto again;
  puts("G"); putu(i);
  return 0;
}
