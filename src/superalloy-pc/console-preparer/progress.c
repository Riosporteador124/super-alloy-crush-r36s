/* Small standalone SDL2 screen: no Unity, shader compilation or game assets.
 * The controller is closed before Unity opens it, and only one profile lives
 * in the game process. Repaint the standalone menu after the frontend handoff;
 * a single software present may leave the first physical scanout black. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef struct SDL_Window SDL_Window;
typedef struct SDL_Renderer SDL_Renderer;
typedef struct SDL_GameController SDL_GameController;
typedef struct SDL_Joystick SDL_Joystick;
typedef struct {int x,y,w,h;} Rect;
typedef union {uint32_t type;uint8_t bytes[56];uint64_t align;} Event;
extern int SDL_Init(uint32_t),SDL_PollEvent(Event*),SDL_NumJoysticks(void),SDL_IsGameController(int);
extern const char *SDL_GetError(void);
extern int SDL_SetHint(const char*,const char*);
extern SDL_Window *SDL_CreateWindow(const char*,int,int,int,int,uint32_t);
extern SDL_Renderer *SDL_CreateRenderer(SDL_Window*,int,uint32_t);
extern int SDL_RenderSetLogicalSize(SDL_Renderer*,int,int),SDL_SetRenderDrawColor(SDL_Renderer*,uint8_t,uint8_t,uint8_t,uint8_t);
extern int SDL_RenderClear(SDL_Renderer*),SDL_RenderFillRect(SDL_Renderer*,const Rect*),SDL_RenderFillRects(SDL_Renderer*,const Rect*,int);
extern void SDL_RenderPresent(SDL_Renderer*),SDL_Delay(uint32_t),SDL_Quit(void);
extern uint32_t SDL_GetTicks(void);
extern SDL_GameController *SDL_GameControllerOpen(int);
extern void SDL_GameControllerClose(SDL_GameController*),SDL_GameControllerUpdate(void);
extern uint8_t SDL_GameControllerGetButton(SDL_GameController*,int);
extern int16_t SDL_GameControllerGetAxis(SDL_GameController*,int);
extern SDL_Joystick *SDL_JoystickOpen(int);
extern void SDL_JoystickClose(SDL_Joystick*),SDL_JoystickUpdate(void);
extern uint8_t SDL_JoystickGetHat(SDL_Joystick*,int),SDL_JoystickGetButton(SDL_Joystick*,int);
extern int16_t SDL_JoystickGetAxis(SDL_Joystick*,int);
extern int SDL_GetRendererOutputSize(SDL_Renderer*,int*,int*),SDL_RenderReadPixels(SDL_Renderer*,const Rect*,uint32_t,void*,int);
static SDL_Renderer *renderer;
static const uint8_t letters[26][7]={
 {14,17,17,31,17,17,17},{30,17,17,30,17,17,30},{14,17,16,16,16,17,14},
 {30,17,17,17,17,17,30},{31,16,16,30,16,16,31},{31,16,16,30,16,16,16},
 {14,17,16,23,17,17,15},{17,17,17,31,17,17,17},{14,4,4,4,4,4,14},
 {7,2,2,2,18,18,12},{17,18,20,24,20,18,17},{16,16,16,16,16,16,31},
 {17,27,21,21,17,17,17},{17,25,21,19,17,17,17},{14,17,17,17,17,17,14},
 {30,17,17,30,16,16,16},{14,17,17,17,21,18,13},{30,17,17,30,20,18,17},
 {15,16,16,14,1,1,30},{31,4,4,4,4,4,4},{17,17,17,17,17,17,14},
 {17,17,17,17,17,10,4},{17,17,17,21,21,21,10},{17,17,10,4,10,17,17},
 {17,17,10,4,4,4,4},{31,1,2,4,8,16,31}};
static const uint8_t numbers[10][7]={
 {14,17,19,21,25,17,14},{4,12,4,4,4,4,14},{14,17,1,2,4,8,31},
 {30,1,1,14,1,1,30},{2,6,10,18,31,2,2},{31,16,16,30,1,1,30},
 {14,16,16,30,17,17,14},{31,1,2,4,8,8,8},{14,17,17,14,17,17,14},
 {14,17,17,15,1,1,14}};
static const uint8_t colon[7]={0,4,4,0,4,4,0},slash[7]={1,2,2,4,8,8,16},blank[7]={0};
static void text(const char *s,int x,int y,int scale,uint8_t r,uint8_t g,uint8_t b){
 Rect pixels[4096];int n=0;SDL_SetRenderDrawColor(renderer,r,g,b,255);
 for(int c=0;s[c];c++){
  const uint8_t *v=s[c]>='A'&&s[c]<='Z'?letters[s[c]-'A']:s[c]>='0'&&s[c]<='9'?numbers[s[c]-'0']:s[c]==':'?colon:s[c]=='/'?slash:blank;
  for(int row=0;row<7;row++)for(int col=0;col<5;col++)if(v[row]&(1<<(4-col))){
   pixels[n++]=(Rect){x+(c*6+col)*scale,y+row*scale,scale,scale};
   if(n==4096){SDL_RenderFillRects(renderer,pixels,n);n=0;}
  }
 }
 if(n)SDL_RenderFillRects(renderer,pixels,n);
}
static void center(const char*s,int y,int scale,int r,int g,int b){text(s,(640-(int)strlen(s)*6*scale)/2,y,scale,r,g,b);}
#include <signal.h>
#include <errno.h>
#include <ctype.h>
static int percent,final_code;
static const char *game_title="INSTALADOR";
static char title[128]="PREPARANDO INSTALADOR",detail[160]="NO APAGUES LA CONSOLA";
static void trim(char *s){for(;*s;s++)if(*s=='\n'||*s=='\r'){*s=0;break;}}
static void read_status(const char *path){
 FILE *f=fopen(path,"r");if(!f)return;
 char line[40];int p=percent,code=final_code;
 if(fgets(line,sizeof(line),f))p=atoi(line);
 if(fgets(title,sizeof(title),f))trim(title);
 if(fgets(detail,sizeof(detail),f))trim(detail);
 if(fgets(line,sizeof(line),f))code=atoi(line);
 fclose(f);percent=p<0?0:p>100?100:p;final_code=code;
}
static void line_text(const char *value,int y,int rgb){
 char part[51];size_t length=strlen(value);
 for(int i=0;i<2&&i*50<(int)length;i++){
  snprintf(part,sizeof(part),"%.50s",value+i*50);
  for(char *s=part;*s;s++)*s=(char)toupper((unsigned char)*s);
  center(part,y+i*24,2,rgb,rgb,rgb);
 }
}
static void screen_setup(uint32_t elapsed){
 SDL_SetRenderDrawColor(renderer,13,17,25,255);SDL_RenderClear(renderer);
 center("PORT HECHO POR DANI",28,2,160,175,194);
 center(game_title,66,strlen(game_title)>18?4:5,246,204,99);
 center(final_code<0?"NO SE PUDO COMPLETAR":"INSTALACION AUTOMATICA",133,2,235,238,242);
 line_text(title,181,245);line_text(detail,237,194);
 Rect bar={55,310,530,26};SDL_SetRenderDrawColor(renderer,35,47,62,255);SDL_RenderFillRect(renderer,&bar);
 bar.w=530*percent/100;SDL_SetRenderDrawColor(renderer,68,171,126,255);SDL_RenderFillRect(renderer,&bar);
 char line[70];snprintf(line,sizeof(line),"%d DE 100    TIEMPO %u:%02u",percent,elapsed/60,elapsed%60);
 center(line,356,2,220,229,239);
 if(final_code<0){center("REVISA EL REGISTRO EN REPORTS",401,2,255,190,130);center("A / B / START: VOLVER A PORTS",435,2,235,238,242);}
 else{center("LA PRIMERA VEZ PUEDE TARDAR",401,2,235,238,242);center("SELECT Y START: CANCELAR",435,2,185,198,211);}
 SDL_RenderPresent(renderer);
}
int main(int argc,char **argv){
 if(argc<3)return 2;
 const char *status=argv[1];pid_t child=(pid_t)strtol(argv[2],0,10);
 if(argc>3&&strlen(argv[3])<=24)game_title=argv[3];
 if(SDL_Init(0x20|0x2000|0x200|0x4000)){fprintf(stderr,"[setup] SDL: %s\n",SDL_GetError());return 2;}
 SDL_Window *window=SDL_CreateWindow("Instalacion del port - Dani",0,0,640,480,0x1001);
 SDL_SetHint("SDL_RENDER_DRIVER","opengles2");renderer=window?SDL_CreateRenderer(window,-1,6):NULL;
 if(window&&!renderer){SDL_SetHint("SDL_RENDER_DRIVER","software");renderer=SDL_CreateRenderer(window,-1,1);}
 if(!renderer){fprintf(stderr,"[setup] video: %s\n",SDL_GetError());SDL_Quit();return 2;}
 SDL_RenderSetLogicalSize(renderer,640,480);
 SDL_GameController *pad=NULL;SDL_Joystick *joy=NULL;
 for(int i=0;i<SDL_NumJoysticks();i++)if(SDL_IsGameController(i)&&(pad=SDL_GameControllerOpen(i)))break;
 if(!pad&&SDL_NumJoysticks())joy=SDL_JoystickOpen(0);
 uint32_t started=SDL_GetTicks(),lastdraw=0;int result=125;
 for(;;){
  Event e;int ack=0,cancel=0;
  while(SDL_PollEvent(&e)){
   if(e.type==0x100)cancel=1;
   if(e.type==0x300){int key;memcpy(&key,e.bytes+20,4);if(key==27)cancel=1;if(key==13||key==32)ack=1;}
  }
  if(pad){SDL_GameControllerUpdate();
   cancel|=SDL_GameControllerGetButton(pad,4)&&SDL_GameControllerGetButton(pad,6);
   ack|=SDL_GameControllerGetButton(pad,0)||SDL_GameControllerGetButton(pad,1)||SDL_GameControllerGetButton(pad,6);
  }else if(joy){SDL_JoystickUpdate();
   cancel|=SDL_JoystickGetButton(joy,6)&&SDL_JoystickGetButton(joy,7);
   ack|=SDL_JoystickGetButton(joy,0)||SDL_JoystickGetButton(joy,1)||SDL_JoystickGetButton(joy,7);
  }
  uint32_t now=SDL_GetTicks();
  if(now-lastdraw>200){
   read_status(status);
   if(child>1&&kill(child,0)&&errno==ESRCH&&final_code==0){final_code=-1;strcpy(title,"EL PREPARADOR SE DETUVO");strcpy(detail,"REVISA ESPACIO Y REGISTRO DE INSTALACION");}
   screen_setup((now-started)/1000);lastdraw=now;
  }
  if(final_code>0){result=0;break;}
  if(cancel)break;
  if(final_code<0&&ack&&now-started>400){result=1;break;}
  SDL_Delay(20);
 }
 if(pad)SDL_GameControllerClose(pad);if(joy)SDL_JoystickClose(joy);SDL_Quit();return result;
}
