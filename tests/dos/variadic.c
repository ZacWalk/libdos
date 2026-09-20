int __int21(int ax, int bx, int cx, int dx);
typedef char *va_list;
#define va_start(ap, last) ((ap) = __args(last))
#define va_arg(ap, type) (*(type *)(((ap) += sizeof(type)) - sizeof(type)))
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
int total(int count, ...) {
  va_list ap; int i; int sum;
  va_start(ap, count);
  sum = 0;
  for (i = 0; i < count; i = i + 1) sum = sum + va_arg(ap, int);
  return sum;
}
void show(char *label, ...) {
  va_list ap;
  va_start(ap, label);
  puts(label);
  putl(va_arg(ap, long));
  putch(va_arg(ap, int));
}
int main(void) {
  puts("A"); putl((long)total(4, 10, 20, 30, 40));
  puts("B"); putl((long)total(1, 7));
  show("C", 100000L * 7, 'z');
  return 0;
}
