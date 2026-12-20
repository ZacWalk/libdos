int __int21(int ax, int bx, int cx, int dx);
extern int __cf;
char mine[64];
char other[64];
int main(void) {
  int i;
  int walked = 0;
  __int21(0x1a00, 0, 0, (int)mine);
  __int21(0x4e00, 0, 0, (int)"*.TXT");
  for (i = 0; i < 30; i = i + 1) {
    __int21(0x1a00, 0, 0, (int)other);
    __int21(0x4e00, 0, 0, (int)"*.DAT");
    __int21(0x1a00, 0, 0, (int)mine);
    __int21(0x4f00, 0, 0, 0);
    if (!__cf) walked = walked + 1;
  }
  __int21(0x0200, 0, 0, walked == 30 ? 'W' : 'N');
  return 0;
}
