#include <assert.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#define STATIC static
#define CONST const
typedef unsigned char UINT8;
typedef char CHAR8;
typedef size_t UINTN;
typedef uint64_t UINT64;
// 只在系统调用诊断返回后选择最近完整参数记录；逐字节有界读取。
STATIC
UINTN
DarwinUserLogStart (CONST UINT8 *Log, UINTN Length, UINTN Fallback, UINT64 Reason, UINT64 Checkpoint)
{
  CONST CHAR8 Marker[] = "user pid ";
  UINTN Index;
  UINTN Match;
  UINTN Start;
  if ((Reason != 2) || (((Checkpoint < 536) || (Checkpoint > 539)) && (Checkpoint != 552) && (Checkpoint != 553))) {
    return Fallback;
  }
  Start = Fallback;
  for (Index = Fallback; Index < Length; Index++) {
    if ((Index != 0) && (Log[Index - 1] != '\n')) { continue; }
    if (Length - Index < sizeof (Marker) - 1) { continue; }
    for (Match = 0; Match < sizeof (Marker) - 1; Match++) {
      if (Log[Index + Match] != (UINT8)Marker[Match]) { break; }
    }
    if (Match == sizeof (Marker) - 1) { Start = Index; }
  }
  return Start;
}

int main(void)
{
  for (size_t length=0;length<32;length++) {
    UINT8 log[32];memset(log,'x',sizeof(log));
    assert(DarwinUserLogStart(log,length,0,2,538)==0);
  }
  const UINT8 log[]="cp 532\nuser pid 1\nuser syscall 4\nuser pc 4294983660\nuser x0 1\nuser x1 1234\nuser x2 5\ncp 536\ncp 537\nuser errno 9\nuser rval0 0\ncp 538\n";
  for (unsigned cp=536;cp<=539;cp++)
    assert(DarwinUserLogStart(log,sizeof(log)-1,0,2,cp)==7);
  assert(DarwinUserLogStart(log,sizeof(log)-1,0,0,538)==0);
  assert(DarwinUserLogStart(log,sizeof(log)-1,0,2,535)==0);
  assert(DarwinUserLogStart(log,sizeof(log)-1,0,2,540)==0);
  assert(DarwinUserLogStart(log,sizeof(log)-1,0,2,551)==0);
  assert(DarwinUserLogStart(log,sizeof(log)-1,0,2,552)==7);
  assert(DarwinUserLogStart(log,sizeof(log)-1,0,2,553)==7);
  assert(DarwinUserLogStart(log,sizeof(log)-1,0,2,554)==0);
  assert(DarwinUserLogStart(log,sizeof(log)-1,8,2,538)==8);
  const UINT8 multiple[]="user pid 1\nuser pid 2\nuser pid";
  assert(DarwinUserLogStart(multiple,sizeof(multiple)-1,0,2,538)==11);
  const UINT8 false_line[]="xuser pid 1\nuser pid";
  assert(DarwinUserLogStart(false_line,sizeof(false_line)-1,0,2,538)==0);
  const UINT8 nul[]={'x',0,'\n','u','s','e','r',' ','p','i','d',' ','1','\n'};
  assert(DarwinUserLogStart(nul,sizeof(nul),0,2,538)==3);
  /* 每种截断长度都用恰好大小的数组，使ASan检查不越过输入末尾。 */
  for(size_t length=1;length<sizeof(log);length++) {
    UINT8 exact[length];memcpy(exact,log,length);
    size_t expected=length>=16?7:0;
    assert(DarwinUserLogStart(exact,length,0,2,538)==expected);
  }
  puts("PASS syscall viewport: actual firmware helper, complete lines, truncation, NUL, checkpoint scope");
  return 0;
}
