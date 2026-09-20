int __int21(int ax, int bx, int cx, int dx);
unsigned __seg(void);
extern int __cf;
char name[16];
unsigned block[7];
char tail[4];
int main(void) {
  name[0] = 'C'; name[1] = ':'; name[2] = 92; name[3] = 'K';
  name[4] = 'I'; name[5] = 'D'; name[6] = '.'; name[7] = 'C';
  name[8] = 'O'; name[9] = 'M'; name[10] = 0;
  tail[0] = 0; tail[1] = 13;
  block[0] = 0; block[1] = (unsigned)tail; block[2] = __seg();
  block[3] = 0x5c; block[4] = __seg(); block[5] = 0x6c; block[6] = __seg();
  __int21(0x0200, 0, 0, 'P');
  __int21(0x4b00, (int)block, 0, (int)name);
  __int21(0x0200, 0, 0, __cf == 0 ? 'Q' : '!');
  return 0;
}
