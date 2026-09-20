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
int failed; int counter; int numbers[8]; long total;
struct point { int x; int y; long z; };
struct point points[4];
void expect(int ok, int id) { if (!ok) { failed = 1; puts("X"); putu(id); } }
int bump(void) { counter = counter + 1; return counter; }
int main(void) {
  int i; int j; long a; int *p; struct point *q; unsigned u; char c;
  failed = 0;
  i = 5; i++; ++i; i--; expect(i == 6, 1);
  i += 10; i -= 6; i = i + 3; expect(i == 13, 2);
  i &= 12; i |= 1; i ^= 5; expect(i == 8, 3);
  j = 4; i = i + j; expect(i == 12, 4);
  i = 5; j = i++; expect(j == 5 && i == 6, 5);
  j = ++i; expect(j == 7 && i == 7, 6);
  total = 100000; total += 100000; a = 7; total = total + a;
  expect(total == 200007, 7);
  numbers[0] = 11; numbers[1] = 22; numbers[2] = 33;
  p = &numbers[0]; p++; expect(*p == 22, 8);
  p += 1; expect(*p == 33, 9); p = p - 2; expect(*p == 11, 10);
  points[1].x = 4; points[1].y = 5; points[1].z = 400000;
  q = &points[1];
  expect(q->x == 4 && q->y == 5 && q->z == 400000, 11);
  q->y = q->y + 2; q->z += 1;
  expect(points[1].y == 7 && points[1].z == 400001, 12);
  i = 3; j = 4;
  expect((i < j) == 1 && (i > j) == 0 && !(i > j), 13);
  expect((i < j) + (j < i) == 1, 14);
  u = 40000; expect(u > 100 && !(u < 100), 15);
  counter = 0; i = bump() + counter; expect(i == 1 || i == 2, 16);
  counter = 0; i = counter + bump(); expect(i == 1 || i == 2, 17);
  a = 0x12345678;
  expect((a >> 16) == 0x1234 && (a >> 8) == 0x123456, 18);
  expect((a << 4) == 0x23456780 && (a & 0xffff) == 0x5678, 19);
  a = -70000;
  expect((a >> 16) == -2 && (a >> 1) == -35000, 20);
  expect(a * 4 == -280000 && a / 8 == -8750, 21);
  i = 100; u = 100;
  expect(i * 8 == 800 && i / 4 == 25, 22);
  expect(u / 8 == 12 && u % 8 == 4, 23);
  expect((i << 3) == 800 && (i >> 2) == 25, 24);
  for (i = 0; i < 8; i++) numbers[i] = i * i;
  j = 0; for (i = 0; i < 8; i++) j += numbers[i];
  expect(j == 140, 25);
  i = 0; j = 0; while (i < 8) { j = j + numbers[i]; i++; }
  expect(j == 140, 26);
  j = 0; i = 0; do { j = j + 1; i++; } while (i < 4);
  expect(j == 4, 27);
  j = 0;
  for (i = 0; i < 20; i++) { if (i == 3) continue; if (i == 6) break; j = j + i; }
  expect(j == 12, 28);
  c = -3; expect(c < 0 && c + 5 == 2, 29);
  numbers[3] = 7; p = &numbers[3];
  (*p)++; expect(numbers[3] == 8, 30);
  ++(*p); expect(numbers[3] == 9, 31);
  *p += 5; expect(numbers[3] == 14, 32);
  *p = *p * 2; expect(numbers[3] == 28, 33);
  q = &points[2]; q->z = 70000; q->z >>= 1;
  expect(points[2].z == 35000, 34);
  if (!failed) puts("OK");
  return 0;
}
