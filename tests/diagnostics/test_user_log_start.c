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
  CONST CHAR8 SyscallMarker[] = "user pid ";
  CONST CHAR8 ExceptionMarker[] = "user exception ";
  CONST CHAR8 RpmMarker[] = "rpm toc begin\n";
  CONST CHAR8 IndexMarker[] = "rpm idx begin\n";
  CONST CHAR8 VersionMarker[] = "rpm ver begin\n";
  CONST CHAR8 RxScanMarker[] = "rpm rx begin\n";
  CONST CHAR8 TailMarker[] = "rpm scan used ";
  CONST CHAR8 AckResultMarker[] = "rpm ack result ";
  CONST CHAR8 PostResultMarker[] = "rpm post result ";
  CONST CHAR8 V0ResultMarker[] = "rpm 568 result ";
  CONST CHAR8 LocalMarker[] = "rpm local cid0 ";
  CONST CHAR8 *Marker;
  UINTN MarkerLength;
  UINTN Index;
  UINTN Match;
  UINTN Start;
  UINTN SearchStart;
  if ((Reason != 2) || (((Checkpoint < 536) || (Checkpoint > 539)) && (Checkpoint != 552) && (Checkpoint != 553) && (Checkpoint != 554) && (Checkpoint != 556) && (Checkpoint != 557) && (Checkpoint != 558) && (Checkpoint != 559) && ((Checkpoint != 560) && (Checkpoint != 561) && (Checkpoint != 562) && (Checkpoint != 563) && (Checkpoint != 564) && (Checkpoint != 568)))) {
    return Fallback;
  }
  if (Checkpoint == 568) {
    Marker = V0ResultMarker;
    MarkerLength = sizeof (V0ResultMarker) - 1;
  } else {
    Marker = (Checkpoint == 564) ? LocalMarker : ((Checkpoint == 563) ? PostResultMarker : ((Checkpoint == 562) ? AckResultMarker : ((Checkpoint == 561) ? TailMarker : ((Checkpoint == 560) ? TailMarker : ((Checkpoint == 559) ? RxScanMarker : ((Checkpoint == 558) ? VersionMarker : ((Checkpoint == 557) ? IndexMarker : ((Checkpoint == 556) ? RpmMarker : ((Checkpoint == 554) ? ExceptionMarker : SyscallMarker)))))))));
    MarkerLength = (Checkpoint == 564) ? sizeof (LocalMarker) - 1 : ((Checkpoint == 563) ? sizeof (PostResultMarker) - 1 : ((Checkpoint == 562) ? sizeof (AckResultMarker) - 1 : ((Checkpoint == 561) ? sizeof (TailMarker) - 1 : ((Checkpoint == 560) ? sizeof (TailMarker) - 1 : ((Checkpoint == 559) ? sizeof (RxScanMarker) - 1 : ((Checkpoint == 558) ? sizeof (VersionMarker) - 1 : ((Checkpoint == 557) ? sizeof (IndexMarker) - 1 : ((Checkpoint == 556) ? sizeof (RpmMarker) - 1 : ((Checkpoint == 554) ? sizeof (ExceptionMarker) - 1 : sizeof (SyscallMarker) - 1)))))))));
  }
  Start = Fallback;
  // RPM诊断包可能超过旧448字节尾窗，从最近标记回看；其他请求保留原范围。
  SearchStart = ((Checkpoint == 556) || (Checkpoint == 557) || (Checkpoint == 558) || (Checkpoint == 559) || (Checkpoint == 560) || (Checkpoint == 561) || (Checkpoint == 562) || (Checkpoint == 563) || (Checkpoint == 564) || (Checkpoint == 568)) ? ((Fallback > 1024) ? Fallback - 1024 : 0) : Fallback;
  for (Index = SearchStart; Index < Length; Index++) {
    if ((Index != 0) && (Log[Index - 1] != '\n')) { continue; }
    if (Length - Index < MarkerLength) { continue; }
    for (Match = 0; Match < MarkerLength; Match++) {
      if (Log[Index + Match] != (UINT8)Marker[Match]) { break; }
    }
    if (Match == MarkerLength) { Start = Index; }
  }
  return Start;
}

STATIC
UINTN
LegacyDarwinUserLogStart (CONST UINT8 *Log, UINTN Length, UINTN Fallback, UINT64 Reason, UINT64 Checkpoint)
{
  CONST CHAR8 SyscallMarker[] = "user pid ";
  CONST CHAR8 ExceptionMarker[] = "user exception ";
  CONST CHAR8 RpmMarker[] = "rpm toc begin\n";
  CONST CHAR8 *Marker;
  UINTN MarkerLength;
  UINTN Index;
  UINTN Match;
  UINTN Start;
  if ((Reason != 2) || (((Checkpoint < 536) || (Checkpoint > 539)) && (Checkpoint != 552) && (Checkpoint != 553) && (Checkpoint != 554) && (Checkpoint != 556))) {
    return Fallback;
  }
  Marker = (Checkpoint == 556) ? RpmMarker : ((Checkpoint == 554) ? ExceptionMarker : SyscallMarker);
  MarkerLength = (Checkpoint == 556) ? sizeof (RpmMarker) - 1 : ((Checkpoint == 554) ? sizeof (ExceptionMarker) - 1 : sizeof (SyscallMarker) - 1);
  Start = Fallback;
  for (Index = Fallback; Index < Length; Index++) {
    if ((Index != 0) && (Log[Index - 1] != '\n')) { continue; }
    if (Length - Index < MarkerLength) { continue; }
    for (Match = 0; Match < MarkerLength; Match++) {
      if (Log[Index + Match] != (UINT8)Marker[Match]) { break; }
    }
    if (Match == MarkerLength) { Start = Index; }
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
  const UINT8 exception[]="prefix\nuser exception 1\nuser code0 1\nuser code1 4294983180\nuser pc 4294983180\nuser sp 6174015424\nuser cpsr 0\nuser x0 1\nuser x1 2\nuser x2 3\nuser x16 93\ncp 554\n";
  assert(DarwinUserLogStart(exception,sizeof(exception)-1,0,2,554)==7);
  assert(DarwinUserLogStart(exception,sizeof(exception)-1,0,0,554)==0);
  assert(DarwinUserLogStart(exception,sizeof(exception)-1,0,2,553)==0);
  const UINT8 mixed[]="user exception 1\nuser pid 1\nuser exception 2\nuser exception";
  assert(DarwinUserLogStart(mixed,sizeof(mixed)-1,0,2,554)==28);
  const UINT8 false_exception[]="xuser exception 1\nuser exception";
  assert(DarwinUserLogStart(false_exception,sizeof(false_exception)-1,0,2,554)==0);
  for(size_t length=1;length<sizeof(exception);length++) {
    UINT8 exact[length];memcpy(exact,exception,length);
    size_t expected=length>=22?7:0;
    assert(DarwinUserLogStart(exact,length,0,2,554)==expected);
  }
  const UINT8 rpm[]="prefix\nrpm toc begin\nrpm pa 7831552\nrpm span 28672\nrpm mapped 1\nrpm diffs 0\nrpm words 64\nrpm0 67727430 00000002 61703272 00000000\ncp 556\n";
  assert(DarwinUserLogStart(rpm,sizeof(rpm)-1,0,2,556)==7);
  assert(DarwinUserLogStart(rpm,sizeof(rpm)-1,0,0,556)==0);
  assert(DarwinUserLogStart(rpm,sizeof(rpm)-1,0,2,555)==0);
  assert(DarwinUserLogStart(rpm,sizeof(rpm)-1,0,2,557)==0);
  assert(DarwinUserLogStart(rpm,sizeof(rpm)-1,8,2,556)==7);
  const UINT8 rpm_multiple[]="rpm toc begin\nrpm toc begin\nrpm toc beg";
  assert(DarwinUserLogStart(rpm_multiple,sizeof(rpm_multiple)-1,0,2,556)==14);
  const UINT8 rpm_false[]="xrpm toc begin\nrpm toc beginX\n";
  assert(DarwinUserLogStart(rpm_false,sizeof(rpm_false)-1,0,2,556)==0);
  for(size_t length=1;length<sizeof(rpm);length++) {
    UINT8 exact[length];memcpy(exact,rpm,length);
    assert(DarwinUserLogStart(exact,length,0,2,556)==(length>=21?7:0));
  }
  /* 原始完整目录包：模拟生产中Length-448作为Fallback，旧helper必须复现截头。 */
  UINT8 full[6000];memset(full,'x',sizeof(full));full[4095]='\n';
  size_t at=4096;
  const char *head="rpm toc begin\nrpm pa 7831552\nrpm span 28672\nrpm mapped 1\nrpm diffs 0\nrpm words 64\n";
  size_t n=strlen(head);memcpy(full+at,head,n);at+=n;
  for(unsigned row=0;row<16;++row) {
    int count=snprintf((char *)full+at,sizeof(full)-at,"rpm%x %08x %08x %08x %08x\n",row,row*4,row*4+1,row*4+2,row*4+3);
    assert(count==41);at+=(size_t)count;
  }
  memcpy(full+at,"cp 556\n",7);at+=7;
  size_t fallback=at-448;
  assert(fallback>4096);
  assert(LegacyDarwinUserLogStart(full,at,fallback,2,556)==fallback);
  assert(DarwinUserLogStart(full,at,fallback,2,556)==4096);
  assert(DarwinUserLogStart(full,at,fallback,2,553)==fallback);
  assert(DarwinUserLogStart(full,at,fallback,0,556)==fallback);
  assert(at-4096<1024 && at-4096>448);
  /* 每个真实尾窗截断点都必须保留包头，并用恰好大小对象检查边界。 */
  for(size_t length=4097;length<=at;++length) {
    UINT8 exact[length];memcpy(exact,full,length);
    size_t f=length-448;
    size_t expected=(length>=4110)?4096:f;
    assert(DarwinUserLogStart(exact,length,f,2,556)==expected);
  }
  const UINT8 idx[]="prefix\nrpm idx begin\nrpm mapped 1\nrpm toc diffs 0\nrpm parse 0\nrpm tx desc 512\nrpm tx size 1784\nrpm rx desc 2304\nrpm rx size 1784\nidx0 00000000 00000008 00000010 00000018\nidx1 00000000 00000008 00000010 00000018\nidx2 00000000 00000008 00000010 00000018\nrpm idx diffs 0\nrpm idx range 1\nrpm toc postdiff 0\ncp 557\n";
  assert(DarwinUserLogStart(idx,sizeof(idx)-1,0,2,557)==7);
  assert(DarwinUserLogStart(idx,sizeof(idx)-1,8,2,557)==7);
  assert(DarwinUserLogStart(idx,sizeof(idx)-1,0,0,557)==0);
  assert(DarwinUserLogStart(idx,sizeof(idx)-1,0,2,556)==0);
  assert(DarwinUserLogStart(idx,sizeof(idx)-1,0,2,558)==0);
  for(size_t length=1;length<sizeof(idx);length++){
    UINT8 exact[length];memcpy(exact,idx,length);
    size_t fallback=(length>448)?length-448:0;
    assert(DarwinUserLogStart(exact,length,fallback,2,557)==(length>=21?7:fallback));
  }
  const UINT8 ver[]="prefix\nrpm ver begin\nrpm mapped 1\nrpm bell mapped 1\nrpm result 4294967232\nrpm stage 6\nrpm sidefx 1\nrpm reads 9000\nrpm data writes 2\nrpm head writes 1\nrpm notify 1\nrpm head ok 1\nrpm elapsed us 2000000\nrpm tx read 8\nrpm tx write 8\nrpm rx read 0\nrpm rx write 8\nrpm rx word0 65537\nrpm rx word1 0\nrpm peer seen 0\nrpm peer cmd 0\nrpm peer features 0\ncp 558\n";
  assert(DarwinUserLogStart(ver,sizeof(ver)-1,0,2,558)==7);
  assert(DarwinUserLogStart(ver,sizeof(ver)-1,100,2,558)==7);
  assert(DarwinUserLogStart(ver,sizeof(ver)-1,0,0,558)==0);
  assert(DarwinUserLogStart(ver,sizeof(ver)-1,0,2,557)==0);
  assert(DarwinUserLogStart(ver,sizeof(ver)-1,0,2,559)==0);
  for(size_t length=1;length<sizeof(ver);length++){
    UINT8 exact[length];memcpy(exact,ver,length);
    size_t fallback=(length>448)?length-448:0;
    assert(DarwinUserLogStart(exact,length,fallback,2,558)==(length>=21?7:fallback));
  }

  const UINT8 rx[]="prefix\nrpm rx begin\nrpm mapped 1\nrpm result 0\nrpm stage 6\nrpm samples 1\nrpm stable 1\nrpm reads 296\nrpm tx read 0\nrpm tx write 8\nrpm rx read 0\nrpm rx write 640\nrpm used 640\nrpm captured 640\nrpm frames 1\nrpm bad off 0\nrpm bad cmd 0\nrpm bad p1 0\nrpm bad p2 0\nrx0 0000 0001 00000000 00000008\ncp 559\n";
  assert(DarwinUserLogStart(rx,sizeof(rx)-1,0,2,559)==7);
  assert(DarwinUserLogStart(rx,sizeof(rx)-1,100,2,559)==7);
  assert(DarwinUserLogStart(rx,sizeof(rx)-1,0,0,559)==0);
  assert(DarwinUserLogStart(rx,sizeof(rx)-1,0,2,558)==0);
  assert(DarwinUserLogStart(rx,sizeof(rx)-1,0,2,560)==0);
  const UINT8 rx_multiple[]="rpm rx begin\nrpm rx begin\nrpm rx beg";
  assert(DarwinUserLogStart(rx_multiple,sizeof(rx_multiple)-1,0,2,559)==13);
  const UINT8 rx_false[]="xrpm rx begin\nrpm rx beginX\n";
  assert(DarwinUserLogStart(rx_false,sizeof(rx_false)-1,0,2,559)==0);
  for(size_t length=1;length<sizeof(rx);length++){
    UINT8 exact[length];memcpy(exact,rx,length);
    assert(DarwinUserLogStart(exact,length,0,2,559)==(length>=20?7:0));
  }

  const UINT8 tail[]="prefix\nrpm combo begin\nrpm scan used 64\nrpm scan captured 64\nrpm scan frames 4\nrpm scan bad off 0\nrpm scan bad cmd 0\nrpm scan bad p1 0\nrpm scan bad p2 0\nrx0 0000 0001 00000000 00000008\nrx1 0000 0001 00000000 00000008\nrx2 0000 0001 00000000 00000008\nrx3 0000 0001 00000000 00000008\ncp 560\n";
  assert(DarwinUserLogStart(tail,sizeof(tail)-1,0,2,560)==23);
  assert(DarwinUserLogStart(tail,sizeof(tail)-1,100,2,560)==23);
  assert(DarwinUserLogStart(tail,sizeof(tail)-1,0,0,560)==0);
  assert(DarwinUserLogStart(tail,sizeof(tail)-1,0,2,559)==0);
  assert(DarwinUserLogStart(tail,sizeof(tail)-1,0,2,561)==23);
  const UINT8 tail_multiple[]="rpm scan used 1\nrpm scan used 2\nrpm scan";
  assert(DarwinUserLogStart(tail_multiple,sizeof(tail_multiple)-1,0,2,560)==16);
  const UINT8 tail_false[]="xrpm scan used 1\nrpm scan usedX\n";
  assert(DarwinUserLogStart(tail_false,sizeof(tail_false)-1,0,2,560)==0);
  for(size_t length=1;length<sizeof(tail);length++){
    UINT8 exact[length];memcpy(exact,tail,length);
    assert(DarwinUserLogStart(exact,length,0,2,560)==(length>=37?23:0));
  }

  const UINT8 open[]="prefix\nrpm open begin\nrpm scan used 64\nrpm scan captured 64\nrpm scan frames 4\nrx0 0000 0001 00000000 00000008\nrx1 0001 0001 00000000 00000008\nrx2 0002 0002 0000000d 00000018\nrx2 open rpm_requests\nrx3 0002 0003 0000000a 00000018\nrx3 open secondary\nrpm open names 2\ncp 561\n";
  assert(DarwinUserLogStart(open,sizeof(open)-1,0,2,561)==22);
  assert(DarwinUserLogStart(open,sizeof(open)-1,100,2,561)==22);
  assert(DarwinUserLogStart(open,sizeof(open)-1,0,0,561)==0);
  assert(DarwinUserLogStart(open,sizeof(open)-1,0,2,562)==0);
  const UINT8 open_only[]="prefix\nrpm open begin\ncp 561\n";
  assert(DarwinUserLogStart(open_only,sizeof(open_only)-1,0,2,560)==0);
  const UINT8 open_multiple[]="rpm scan used 1\nrpm scan used 2\nrpm scan";
  assert(DarwinUserLogStart(open_multiple,sizeof(open_multiple)-1,0,2,561)==16);
  const UINT8 open_false[]="xrpm scan used 1\nrpm scan usedX\n";
  assert(DarwinUserLogStart(open_false,sizeof(open_false)-1,0,2,561)==0);
  for(size_t length=1;length<sizeof(open);length++){
    UINT8 exact[length];memcpy(exact,open,length);
    assert(DarwinUserLogStart(exact,length,0,2,561)==(length>=36?22:0));
  }

  const UINT8 ack[]="prefix\nrpm ack begin\nrpm ack result 0\nrpm ack ch0 2\nrpm ack ch1 3\nrpm ack tx before 8\nrpm ack tx next 24\nrpm ack tx after 24\nrpm ack delivered 1\nrpm ack rx before 0\nrpm ack rx after 64\nrpm ack data writes 4\nrpm ack index writes 2\nrpm ack notify 1\nrpm ack sidefx 1\nrpm ack complete 1\ncp 562\n";
  assert(DarwinUserLogStart(ack,sizeof(ack)-1,0,2,562)==21);
  assert(DarwinUserLogStart(ack,sizeof(ack)-1,100,2,562)==21);
  assert(DarwinUserLogStart(ack,sizeof(ack)-1,0,0,562)==0);
  assert(DarwinUserLogStart(ack,sizeof(ack)-1,0,2,563)==0);
  const UINT8 ack_only[]="prefix\nrpm ack begin\ncp 562\n";
  assert(DarwinUserLogStart(ack_only,sizeof(ack_only)-1,0,2,561)==0);
  const UINT8 ack_multiple[]="rpm ack result 1\nrpm ack result 2\nrpm ack result";
  assert(DarwinUserLogStart(ack_multiple,sizeof(ack_multiple)-1,0,2,562)==17);
  const UINT8 ack_false[]="xrpm ack result 1\nrpm ack resultX\n";
  assert(DarwinUserLogStart(ack_false,sizeof(ack_false)-1,0,2,562)==0);
  for(size_t length=1;length<sizeof(ack);length++){
    UINT8 exact[length];memcpy(exact,ack,length);
    assert(DarwinUserLogStart(exact,length,0,2,562)==(length>=36?21:0));
  }

  const UINT8 post[]="prefix\nrpm post begin\nrpm post result 0\nrpm post stage 4\nrpm post attempts 31\nrpm post observed 0\nrpm post rx read 64\nrpm post rx write 64\nrpm post used 0\nrpm post frames 0\nrpm post bad off 0\nrpm post bad cmd 0\ncp 563\n";
  assert(DarwinUserLogStart(post,sizeof(post)-1,0,2,563)==22);
  assert(DarwinUserLogStart(post,sizeof(post)-1,100,2,563)==22);
  assert(DarwinUserLogStart(post,sizeof(post)-1,0,0,563)==0);
  assert(DarwinUserLogStart(post,sizeof(post)-1,0,2,564)==0);
  const UINT8 post_only[]="prefix\nrpm post begin\ncp 563\n";
  assert(DarwinUserLogStart(post_only,sizeof(post_only)-1,0,2,562)==0);
  const UINT8 post_multiple[]="rpm post result 1\nrpm post result 2\nrpm post result";
  assert(DarwinUserLogStart(post_multiple,sizeof(post_multiple)-1,0,2,563)==18);
  for(size_t length=1;length<sizeof(post);length++){
    UINT8 exact[length];memcpy(exact,post,length);
    assert(DarwinUserLogStart(exact,length,0,2,563)==(length>=38?22:0));
  }

  const UINT8 local[]="prefix\nrpm local begin\nrpm local cid0 11\nrpm local cid1 12\nrpm local tx before 24\nrpm local tx next 72\nrpm local tx after 72\nrpm local tx seen 1\nrpm local opens 2\nrpm local acks 2\nrpm local rx before 64\nrpm local rx after 80\nrpm local scans 1\nrpm local key0 1\nrpm local key1 1\nrpm local data writes 12\nrpm local index writes 2\nrpm local notify 1\nrpm local sidefx 1\nrpm local ready 1\ncp 564\n";
  assert(DarwinUserLogStart(local,sizeof(local)-1,0,2,564)==23);
  assert(DarwinUserLogStart(local,sizeof(local)-1,100,2,564)==23);
  assert(DarwinUserLogStart(local,sizeof(local)-1,0,0,564)==0);
  assert(DarwinUserLogStart(local,sizeof(local)-1,0,2,568)==0);
  const UINT8 local_multiple[]="rpm local cid0 1\nrpm local cid0 2\nrpm local cid0";
  assert(DarwinUserLogStart(local_multiple,sizeof(local_multiple)-1,0,2,564)==17);
  for(size_t length=1;length<sizeof(local);length++){
    UINT8 exact[length];memcpy(exact,local,length);
    assert(DarwinUserLogStart(exact,length,0,2,564)==(length>=38?23:0));
  }
  const UINT8 v0[]="rpm 568 result 0\nrpm 568 ready 1\nemmc 568 result 0\nemmc 568 stable 1\nclock result 0\nclock ahb before 536903681\nclock apps before 2147483649\nclock cmd before 2147483648\nclock cfg before 305419896\nclock m before 287454020\nclock n before 1432778632\nclock d before 2578103244\nclock ahb after 536903681\nclock apps after 536903682\nclock cmd after 2\nclock cfg after 305419798\nclock m after 287454017\nclock n after 1432778492\nclock d after 2578103259\nclock writes 8\nclock polls 4\nclock ready 1\ncp 568\n";
  assert(DarwinUserLogStart(v0,sizeof(v0)-1,0,2,568)==0);
  assert(DarwinUserLogStart(v0,sizeof(v0)-1,100,2,568)==0);
  assert(DarwinUserLogStart(v0,sizeof(v0)-1,0,0,568)==0);
  assert(DarwinUserLogStart(v0,sizeof(v0)-1,0,2,564)==0);
  const UINT8 v0_multiple[]="rpm 568 result 1\nrpm 568 result 2\nx";
  assert(DarwinUserLogStart(v0_multiple,sizeof(v0_multiple)-1,0,2,568)==17);
  for(size_t length=1;length<sizeof(v0);length++){
    UINT8 exact[length];memcpy(exact,v0,length);
    assert(DarwinUserLogStart(exact,length,100,2,568)==(length>=15?0:100));
  }
  puts("PASS syscall viewport: actual firmware helper, complete lines, truncation, NUL, checkpoint scope");
  return 0;
}
