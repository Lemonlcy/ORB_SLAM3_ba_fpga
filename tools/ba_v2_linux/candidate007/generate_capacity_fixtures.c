/* Frozen baremetal candidate007 fixture builders, Linux host exporter only.
 * Source SHA256: 66fca9487a61eb6bc16c002601489febbc61dfc5eeef7d13c1a81cafec16a156
 * These expected words are existing board-tested references, not a new oracle.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
typedef uint32_t u32;
#define NEED(b) do{if(!(b)){fprintf(stderr,"builder assertion line %d\n",__LINE__);return 1;}}while(0)
static u32 capacity_records[771906],capacity_gold[12672];
static int build_capacity(void){
 u32 pos=0,i,j,c,r,p,t,pose,active_pose;
 const u32 pose_gold[6]={0x3df800f8u,0x3e840084u,0x3ebf00c0u,0x3f000000u,0x3f200000u,0x3f400000u};const u32 point_gold[3]={0x3e7fe100u,0xbf001080u,0x3dff40ffu};
 const u32 bp[6]={0x3f000000,0x3f800000,0x3fc00000,0x40000000,0x40200000,0x40400000};
 const u32 bl[3]={0x3e800000,0xbf000000,0x3e000000};
 for(i=0;i<64;++i)for(j=0;j<=i;++j){
 capacity_records[pos++]=1;capacity_records[pos++]=38;capacity_records[pos++]=i;capacity_records[pos++]=j;
 for(c=0;c<6;++c)for(r=0;r<6;++r)capacity_records[pos++]=i==j && r==c?0x40800000:0;
 }
 for(i=0;i<64;++i){capacity_records[pos++]=2;capacity_records[pos++]=7;capacity_records[pos++]=i;
 for(r=0;r<6;++r)capacity_records[pos++]=bp[r];}
 for(p=0;p<4096;++p){active_pose=p%64;
 capacity_records[pos++]=3;capacity_records[pos++]=14+19*8;capacity_records[pos++]=p;capacity_records[pos++]=8;
 for(c=0;c<3;++c)for(r=0;r<3;++r)capacity_records[pos++]=r==c?0x3f800000:0;
 for(r=0;r<3;++r)capacity_records[pos++]=bl[r];
 /* Eight sorted real declared neighbors; one carries nonzero B. No truncation. */
 for(pose=0;pose<64;++pose){t=(pose+64-active_pose)%64;if(t>=8)continue;
 capacity_records[pos++]=pose;
 for(c=0;c<3;++c)for(r=0;r<6;++r)capacity_records[pos++]=pose==active_pose && r==c?0x3a800000:0;}
 }
 capacity_records[pos++]=4;capacity_records[pos++]=0;NEED(pos==771906);
 for(i=0;i<64;++i)for(r=0;r<6;++r)capacity_gold[6*i+r]=pose_gold[r];
 for(p=0;p<4096;++p)for(r=0;r<3;++r)capacity_gold[384+3*p+r]=point_gold[r];
 return 0;
}
static int build_m2_capacity(void){
 u32 pos=0,i,j,c,r,p,pose;
 const u32 xp[12]={0x3de3a785u,0x3f2abda5u,0x3f1c832cu,0x3f638e39u,0x3f8e38e4u,0x3faaaaabu,0x3de3a783u,0x3f2abda3u,0x3f1c832au,0x3f638e39u,0x3f8e38e3u,0x3faaaaaau};const u32 xl[6]={0x3e7fe38bu,0xbf002aafu,0x3dfec6fau,0x3e7fe38bu,0xbf002aafu,0x3dfec6fau};
 const u32 bp[6]={0x3f800000,0x40000000,0x40400000,0x40800000,0x40a00000,0x40c00000};
 const u32 bl[3]={0x3e800000,0xbf000000,0x3e000000};
 for(i=0;i<2;++i)for(j=0;j<=i;++j){
 capacity_records[pos++]=1;capacity_records[pos++]=38;capacity_records[pos++]=i;capacity_records[pos++]=j;
 for(c=0;c<6;++c)for(r=0;r<6;++r)capacity_records[pos++]=r==c?(i==j?0x40800000:0x3f000000):0;
 }
 for(i=0;i<2;++i){capacity_records[pos++]=2;capacity_records[pos++]=7;capacity_records[pos++]=i;for(r=0;r<6;++r)capacity_records[pos++]=bp[r];}
 for(p=0;p<4096;++p){
 capacity_records[pos++]=3;capacity_records[pos++]=52;capacity_records[pos++]=p;capacity_records[pos++]=2;
 for(c=0;c<3;++c)for(r=0;r<3;++r)capacity_records[pos++]=r==c?0x3f800000:0;
 for(r=0;r<3;++r)capacity_records[pos++]=bl[r];
 for(pose=0;pose<2;++pose){capacity_records[pos++]=pose;
 for(c=0;c<3;++c)for(r=0;r<6;++r)capacity_records[pos++]=pose==(p%2) && r==c?0x3a800000:0;}
 }
 capacity_records[pos++]=4;capacity_records[pos++]=0;NEED(pos==221324);
 for(i=0;i<12;++i)capacity_gold[i]=xp[i];
 for(p=0;p<4096;++p)for(r=0;r<3;++r)capacity_gold[12+3*p+r]=xl[3*(p%2)+r];
 return 0;
}
static int build_high_degree(void){
 u32 pos=0,i,j,c,r,pose;
 const u32 active[6]={0x3dffe004u,0x3e801002u,0x3ebffc02u,0x3f000000u,0x3f200000u,0x3f400000u};const u32 plain[6]={0x3e000000u,0x3e800000u,0x3ec00000u,0x3f000000u,0x3f200000u,0x3f400000u};const u32 xl[3]={0x3e7fe004u,0xbf001002u,0x3dff4004u};
 const u32 bp[6]={0x3f000000,0x3f800000,0x3fc00000,0x40000000,0x40200000,0x40400000};
 const u32 bl[3]={0x3e800000,0xbf000000,0x3e000000};
 for(i=0;i<64;++i)for(j=0;j<=i;++j){
 capacity_records[pos++]=1;capacity_records[pos++]=38;capacity_records[pos++]=i;capacity_records[pos++]=j;
 for(c=0;c<6;++c)for(r=0;r<6;++r)capacity_records[pos++]=i==j && r==c?0x40800000:0;
 }
 for(i=0;i<64;++i){capacity_records[pos++]=2;capacity_records[pos++]=7;capacity_records[pos++]=i;for(r=0;r<6;++r)capacity_records[pos++]=bp[r];}
 capacity_records[pos++]=3;capacity_records[pos++]=1230;capacity_records[pos++]=0;capacity_records[pos++]=64;
 for(c=0;c<3;++c)for(r=0;r<3;++r)capacity_records[pos++]=r==c?0x3f800000:0;
 for(r=0;r<3;++r)capacity_records[pos++]=bl[r];
 for(pose=0;pose<64;++pose){capacity_records[pos++]=pose;for(c=0;c<3;++c)for(r=0;r<6;++r)capacity_records[pos++]=pose==0 && r==c?0x3a800000:0;}
 capacity_records[pos++]=4;capacity_records[pos++]=0;NEED(pos==85010);
 for(pose=0;pose<64;++pose)for(r=0;r<6;++r)capacity_gold[pose*6+r]=pose==0?active[r]:plain[r];
 for(r=0;r<3;++r)capacity_gold[384+r]=xl[r];
 return 0;
}
static int build_output_boundary(u32 n){
 u32 pos=0,i,j,c,r,p;
 const u32 bp[6]={0x3f000000,0x3f800000,0x3fc00000,0x40000000,0x40200000,0x40400000};
 const u32 xp[6]={0x3e000000,0x3e800000,0x3ec00000,0x3f000000,0x3f200000,0x3f400000};
 const u32 bl[3]={0x3e800000,0xbf000000,0x3e000000};
 NEED(n==76 || n==77);
 for(i=0;i<2;++i)for(j=0;j<=i;++j){
  capacity_records[pos++]=1;capacity_records[pos++]=38;capacity_records[pos++]=i;capacity_records[pos++]=j;
  for(c=0;c<6;++c)for(r=0;r<6;++r)capacity_records[pos++]=i==j && r==c?0x40800000:0;
 }
 for(i=0;i<2;++i){capacity_records[pos++]=2;capacity_records[pos++]=7;capacity_records[pos++]=i;for(r=0;r<6;++r)capacity_records[pos++]=bp[r];}
 for(p=0;p<n;++p){
  capacity_records[pos++]=3;capacity_records[pos++]=14;capacity_records[pos++]=p;capacity_records[pos++]=0;
  for(c=0;c<3;++c)for(r=0;r<3;++r)capacity_records[pos++]=r==c?0x3f800000:0;
  for(r=0;r<3;++r)capacity_records[pos++]=bl[r];
 }
 capacity_records[pos++]=4;capacity_records[pos++]=0;NEED(pos==140+16*n);
 for(i=0;i<2;++i)for(r=0;r<6;++r)capacity_gold[6*i+r]=xp[r];
 for(p=0;p<n;++p)for(r=0;r<3;++r)capacity_gold[12+3*p+r]=bl[r];
 return 0;
}

static int save(const char *base,const char*name,u32 m,u32 n,u32 e,u32 u,u32 count){
 char p[4096];FILE*f;u32 i,sum=0;
 snprintf(p,sizeof(p),"%s/%s",base,name);if(mkdir(p,0755))return 2;
 snprintf(p,sizeof(p),"%s/%s/records.hex",base,name);f=fopen(p,"w");if(!f)return 2;
 for(i=0;i<count;++i){sum+=capacity_records[i];fprintf(f,"%08x\n",capacity_records[i]);}fclose(f);
 snprintf(p,sizeof(p),"%s/%s/baremetal.hex",base,name);f=fopen(p,"w");if(!f)return 2;
 for(i=0;i<6*m+3*n;++i)fprintf(f,"%08x\n",capacity_gold[i]);fclose(f);
 snprintf(p,sizeof(p),"%s/%s/config.hex",base,name);f=fopen(p,"w");if(!f)return 2;
 fprintf(f,"%08x\n%08x\n%08x\n%08x\n%08x\n%08x\n",m,n,e,u,count,sum);fclose(f);return 0;
}
int main(int argc,char**argv){if(argc!=2)return 2;
 if(build_capacity()||save(argv[1],"general_max",64,4096,32768,2080,771906))return 1;
 if(build_m2_capacity()||save(argv[1],"m2_max",2,4096,8192,3,221324))return 1;
 if(build_high_degree()||save(argv[1],"degree64",64,1,64,2080,85010))return 1;
 if(build_output_boundary(76)||save(argv[1],"output240",2,76,0,3,1356))return 1;
 if(build_output_boundary(77)||save(argv[1],"output243",2,77,0,3,1372))return 1;
 if(build_output_boundary(76))return 1;
 capacity_records[138]=4;capacity_records[139]=0;
 if(save(argv[1],"n0",2,0,0,3,140))return 1;
 puts("FROZEN_FIXTURE_EXPORT_COMPLETE_NO_PL_EXECUTION");return 0;
}
