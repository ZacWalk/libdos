int __int21(int ax, int bx, int cx, int dx);
unsigned __seg(void);
extern int __cf;
char tail[130];
unsigned block[7];
int run(char *line) {
  int n = 0;
  while (line[n] != 0) { tail[n + 1] = line[n]; ++n; }
  tail[0] = n; tail[n + 1] = 13;
  block[0] = 0; block[1] = (unsigned)tail; block[2] = __seg();
  block[3] = 0x5c; block[4] = __seg(); block[5] = 0x6c; block[6] = __seg();
  __int21(0x4b00, (int)block, 0, (int)"C:\\COMMAND.COM");
  return 0;
}
int main(void) {
  run(" /C echo .done> DOT.TXT");
  run(" /C echo.> BLANK.TXT");
  run(" /C echo y.obj >> X.RSP");
  run(" /C del KEEP\\*.*");
  run(" /C del GONE < YES.TXT");
  run(" /C copy /b A.LOG+NOSUCH.TXT TARGET.TXT");
  run(" /C copy /b A.LOG+B.LOG A.LOG");
  run(" /C set > ENV.TXT");
  run(" /C del *.LOG");
  return 0;
}
