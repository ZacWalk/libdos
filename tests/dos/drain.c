int __int21(int ax, int bx, int cx, int dx);
int main(void) {
  int h;
  int n;
  int ok;
  h = __int21(0x3d00, 0, 0, (int)"C:\\IN.TXT");
  __int21(0x4600, h, 0, 0);
  ok = (__int21(0x4406, 0, 0, 0) & 0xff) == 0xff;
  for (n = 0; n < 100 && (__int21(0x0b00, 0, 0, 0) & 0xff) != 0; n = n + 1) __int21(0x0800, 0, 0, 0);
  ok = ok && n == 3 && (__int21(0x4406, 0, 0, 0) & 0xff) == 0;
  ok = ok && (__int21(0x0600, 0, 0, 0xff) & 0xff) == 0;
  __int21(0x0200, 0, 0, ok ? 'E' : 'N');
  return 0;
}
