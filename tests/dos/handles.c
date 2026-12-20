int __int21(int ax, int bx, int cx, int dx);
int main(void) {
  int h = __int21(0x3c00, 0, 0, (int)"OUT.TXT");
  int d;
  __int21(0x4000, h, 2, (int)"AB");
  d = __int21(0x4500, h, 0, 0);
  __int21(0x4000, d, 1, (int)"C");
  __int21(0x3e00, d, 0, 0);
  __int21(0x4600, h, 1, 0);
  __int21(0x0900, 0, 0, (int)"D$");
  __int21(0x3e00, h, 0, 0);
  h = __int21(0x3c00, 0, 0, (int)"LONGFILENAME.TEXT");
  __int21(0x3e00, h, 0, 0);
  h = __int21(0x3d01, 0, 0, (int)"NUL");
  __int21(0x4000, h, 5, (int)"lost!");
  __int21(0x3e00, h, 0, 0);
  return 0;
}
