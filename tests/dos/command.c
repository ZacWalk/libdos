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
  if (__cf) return 9;
  return __int21(0x4d00, 0, 0, 0) & 0xff;
}
int main(void) {
  int code;
  run(" /C echo hello > HELLO.TXT");
  run(" /C copy /b A.TXT+B.TXT C.TXT");
  run(" /C ren C.TXT D.TXT");
  run(" /C del A.TXT");
  run(" /C if exist D.TXT echo yes> E.TXT");
  run(" /C if not exist A.TXT type B.TXT > F.TXT");
  code = run(" /C kid one two>KID.TXT");
  __int21(0x0200, 0, 0, '0' + code);
  code = run(" /C tool x");
  __int21(0x0200, 0, 0, '0' + code);
  code = run(" /C nosuch");
  __int21(0x0200, 0, 0, '0' + code);
  if (run(" /C call call call call call call if 1==1 for %x in (one two) do echo %x>>NEST.TXT") != 0) return 1;
  if (run(" /C call call call call call call call call call echo no>DEEP.TXT") != 1) return 2;
  return 0;
}
