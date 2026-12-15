// Local-only orthographic rasterizer for static GLB fallback. Reads a simple validated triangle stream.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <limits>
#include <vector>

struct V { float x,y,z; V operator+(V r) const { return {x+r.x,y+r.y,z+r.z}; } V operator-(V r) const { return {x-r.x,y-r.y,z-r.z}; } V operator*(float s) const { return {x*s,y*s,z*s}; } };
float dot(V a,V b) { return a.x*b.x+a.y*b.y+a.z*b.z; }
V cross(V a,V b) { return {a.y*b.z-a.z*b.y,a.z*b.x-a.x*b.z,a.x*b.y-a.y*b.x}; }
V normal(V a) { float len=std::sqrt(dot(a,a)); return len>1e-12f?a*(1.f/len):V{0,1,0}; }
struct Vertex { V p,n; };
struct Pixel { std::array<uint8_t,4> rgba{0,0,0,0}; };
struct Tri { std::array<Vertex,3> v; V color; };
struct Screen { float x,y,z; };
float edge(Screen a,Screen b,float x,float y) { return (x-a.x)*(b.y-a.y)-(y-a.y)*(b.x-a.x); }

int main(int argc,char** argv) {
  if(argc!=12) return 1;
  std::ifstream in(argv[1],std::ios::binary);
  const V forward=normal({std::stof(argv[3]),std::stof(argv[4]),std::stof(argv[5])});
  const V upInput={std::stof(argv[6]),std::stof(argv[7]),std::stof(argv[8])};
  if(std::abs(dot(normal(upInput),forward))>.999f) return 2;
  const V right=normal(cross(upInput,forward)),up=cross(forward,right);
  const int width=std::stoi(argv[9]),height=std::stoi(argv[10]);
  const float fill=std::stof(argv[11]);
  if(width<100||height<100||width>4000||height>4000||fill<.5f||fill>.98f) return 3;
  uint32_t count=0;
  in.read(reinterpret_cast<char*>(&count),sizeof count);
  if(!in || count==0 || count>700000) return 4;
  static_assert(sizeof(Tri)==21*sizeof(float));
  std::vector<Tri> tris(count);
  in.read(reinterpret_cast<char*>(tris.data()),tris.size()*sizeof(Tri));
  if(!in || in.peek()!=EOF) return 5;
  float x0=1e9f,x1=-1e9f,y0=1e9f,y1=-1e9f;
  for(Tri& t:tris) for(Vertex& v:t.v) {
    const V p=v.p;
    v.p={dot(p,right),dot(p,up),dot(p,forward)};
    x0=std::min(x0,v.p.x);x1=std::max(x1,v.p.x);y0=std::min(y0,v.p.y);y1=std::max(y1,v.p.y);
  }
  const float scale=fill*std::min(float(width)/(x1-x0),float(height)/(y1-y0));
  const float tx=width*.5f-(x0+x1)*.5f*scale,ty=height*.5f+(y0+y1)*.5f*scale;
  std::vector<float> depth(size_t(width)*height,-1e10f);
  std::vector<Pixel> pixels(depth.size());
  const V key=normal(up*.80f+right*(-.52f)+forward*.42f),fillLight=normal(up*.10f+right*.70f+forward*.36f);
  for(const Tri& t:tris) {
    Screen a[3];
    for(int j=0;j<3;j++) a[j]={tx+t.v[j].p.x*scale,ty-t.v[j].p.y*scale,t.v[j].p.z};
    const float area=edge(a[0],a[1],a[2].x,a[2].y);
    if(std::abs(area)<1e-7f) continue;
    const int lx=std::max(0,int(std::floor(std::min({a[0].x,a[1].x,a[2].x})))),rx=std::min(width-1,int(std::ceil(std::max({a[0].x,a[1].x,a[2].x}))));
    const int ly=std::max(0,int(std::floor(std::min({a[0].y,a[1].y,a[2].y})))),ry=std::min(height-1,int(std::ceil(std::max({a[0].y,a[1].y,a[2].y}))));
    for(int y=ly;y<=ry;y++) for(int x=lx;x<=rx;x++) {
      const float w0=edge(a[1],a[2],x+.5f,y+.5f)/area,w1=edge(a[2],a[0],x+.5f,y+.5f)/area,w2=1.f-w0-w1;
      if(std::min({w0,w1,w2})<-.0001f) continue;
      const float z=w0*a[0].z+w1*a[1].z+w2*a[2].z;
      const size_t index=size_t(y)*width+x;
      if(z<=depth[index]) continue;
      depth[index]=z;
      V n=normal(t.v[0].n*w0+t.v[1].n*w1+t.v[2].n*w2);
      if(dot(n,forward)<0) n=n*(-1.f);
      const float lit=.70f+.39f*std::max(0.f,dot(n,key))+.16f*std::max(0.f,dot(n,fillLight));
      const auto rgb=[lit](float c){return uint8_t(std::clamp(9.f+c*lit,0.f,255.f));};
      pixels[index].rgba={rgb(t.color.x),rgb(t.color.y),rgb(t.color.z),255};
    }
  }
  // Small depth discontinuity accent to separate physically distinct overlapping pieces.
  for(int y=1;y<height-1;y++) for(int x=1;x<width-1;x++) {
    const size_t i=size_t(y)*width+x;
    if(!pixels[i].rgba[3])continue;
    const float ahead=std::max({depth[i-1],depth[i+1],depth[i-width],depth[i+width]});
    if(ahead-depth[i]>.009f) for(int c=0;c<3;c++) pixels[i].rgba[c]=uint8_t(pixels[i].rgba[c]*.77f);
  }
  std::ofstream out(argv[2],std::ios::binary);
  static_assert(sizeof(Pixel)==4);
  out.write(reinterpret_cast<const char*>(pixels.data()),pixels.size()*sizeof(Pixel));
  return out.good()?0:6;
}
