int __int21(int ax, int bx, int cx, int dx);
int main(void) {
  unsigned char *tail = (unsigned char *)0x80;
  __int21(0x4000, 1, tail[0], 0x81);
  return 3;
}
