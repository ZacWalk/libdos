int __int13(int ax, int bx, int cx, int dx);
int __int21(int ax, int bx, int cx, int dx);
extern int __cf;
int main(void) {
  int ax;
  __int13(0x0000, 0, 0, 0x80);
  __int21(0x0200, 0, 0, __cf == 0 ? 'R' : '!');
  ax = __int13(0x0800, 0, 0, 0x80);
  __int21(0x0200, 0, 0, __cf != 0 && (ax >> 8) == 1 ? 'F' : '!');
  return 0;
}
