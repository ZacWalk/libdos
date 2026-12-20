int __int21(int ax, int bx, int cx, int dx);
unsigned __seg(void);
unsigned block[7];
char tail[2];
int main(void) {
  tail[0] = 0; tail[1] = 13;
  block[0] = 0; block[1] = (unsigned)tail; block[2] = __seg();
  block[3] = 0x5c; block[4] = __seg(); block[5] = 0x6c; block[6] = __seg();
  __int21(0x4b00, (int)block, 0, (int)"C:\\SUB\\WAITS.COM");
  return 0;
}
