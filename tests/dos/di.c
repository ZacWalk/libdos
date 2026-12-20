int __int13(int ax, int bx, int cx, int dx);
int __int21(int ax, int bx, int cx, int dx);
unsigned char clobber[4] = {0xbf, 0xef, 0xbe, 0xcf};
int main(void) {
  int i;
  int a;
  int b;
  __int21(0x2513, 0, 0, (int)clobber);
  a = 0;
  b = 0;
  for (i = 0; i < 5; i = i + 1) {
    __int13(0x0800, 0, 0, 0x80);
    a = a + i;
    b = b + 2;
  }
  __int21(0x0200, 0, 0, a == 10 && b == 10 && i == 5 ? 'D' : '!');
  return 0;
}
