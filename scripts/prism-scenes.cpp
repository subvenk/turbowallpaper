#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <numbers>
#include <stdexcept>
#include <vector>

// The canvas uses 1280x720 design coordinates and samples twice per unit.
namespace {
constexpr int width = 2560;
constexpr int height = 1440;
constexpr float right = 1280;
constexpr float bottom = 720;
constexpr float pi = std::numbers::pi_v<float>;
using Size = std::size_t;

float clamp(float v) { return std::clamp(v, 0.f, 1.f); }
float sq(float v) { return v * v; }
float smooth(float low, float high, float v) {
    const float t = clamp((v - low) / (high - low));
    return t * t * (3.f - 2.f * t);
}
float random(std::uint32_t seed) {
    seed = (seed ^ (seed >> 16)) * 0x7feb352d;
    seed = (seed ^ (seed >> 15)) * 0x846ca68b;
    return float((seed ^ (seed >> 16)) & 65535) / 65535.f;
}
float noise(float x, unsigned seed) {
    const int cell = static_cast<int>(std::floor(x));
    const float f = x - cell;
    return std::lerp(random(cell + seed), random(cell + seed + 1), f * f * (3.f - 2.f * f));
}
float ridges(float x, unsigned seed) {
    float amplitude = .5f, sum = 0;
    for (int octave = 0; octave < 6; ++octave) {
        sum += amplitude * noise(x, seed + octave * 1357);
        amplitude *= .52f;
        x = 2.08f * x + 11.4f;
    }
    return sum;
}

struct Point { float x, y; };

struct Color {
    float r, g, b;
    Color(float r, float g, float b) : r(r), g(g), b(b) {}
    Color(unsigned rgb = 0) : Color(float((rgb >> 16) & 255), float((rgb >> 8) & 255), float(rgb & 255)) {}
    Color operator+(Color other) const { return {r + other.r, g + other.g, b + other.b}; }
    Color operator*(float scale) const { return {r * scale, g * scale, b * scale}; }
};
Color blend(Color a, Color b, float amount) {
    return a * (1 - clamp(amount)) + b * clamp(amount);
}

struct Canvas {
    std::vector<Color> image = std::vector<Color>(Size(width) * height);
    std::vector<float> depth = std::vector<float>(Size(width) * height, .07f);
    Color& at(int x, int y) { return image[Size(y) * width + x]; }
    void paint(int x, int y, Color color, float strength, float distance) {
        const auto i = Size(y) * width + x;
        image[i] = blend(image[i], color, strength);
        if (distance >= 0) depth[i] = std::lerp(depth[i], distance, clamp(strength));
    }

    template<class F>
    void stamp(float x0, float y0, float x1, float y1, Color color, float distance, F coverage) {
        const int left = std::max(0, int((x0 - 1) * 2));
        const int top = std::max(0, int((y0 - 1) * 2));
        const int right_px = std::min(width, int((x1 + 2) * 2));
        const int bottom_px = std::min(height, int((y1 + 2) * 2));
        for (int y = top; y < bottom_px; ++y) {
            for (int x = left; x < right_px; ++x) {
                const auto value = coverage(.5f * x + .25f, .5f * y + .25f);
                if (value > 0) paint(x, y, color, value, distance);
            }
        }
    }

    void oval(float x, float y, float rx, float ry, Color color, float distance) {
        stamp(x - rx, y - ry, x + rx, y + ry, color, distance, [&](float a, float b) {
            const float d = std::sqrt(sq((a - x) / rx) + sq((b - y) / ry));
            return clamp(.5f + (1 - d) * 2 * std::min(rx, ry));
        });
    }

    void glow(float x, float y, float rx, float ry, Color color, float opacity) {
        stamp(x-rx, y-ry, x+rx, y+ry, color, -1, [&](float a, float b) {
            return opacity * sq(clamp(1 - sq((a - x) / rx) - sq((b - y) / ry)));
        });
    }

    void line(Point a, Point b, float radius, Color color, float distance) {
        const float dx = b.x - a.x, dy = b.y - a.y;
        const float d = std::max(.001f, dx*dx + dy*dy);
        stamp(std::min(a.x,b.x)-radius, std::min(a.y,b.y)-radius,
              std::max(a.x,b.x)+radius, std::max(a.y,b.y)+radius, color, distance,
              [&](float x,float y) {
            const float t = clamp(((x-a.x)*dx+(y-a.y)*dy) / d);
            return clamp(.5f + 2 * (radius-std::sqrt(sq(x-a.x-t*dx)+sq(y-a.y-t*dy))));
        });
    }

    void polygon(std::initializer_list<Point> vertices, Color color, float distance) {
        float left=right, top=bottom, end=0, low=0;
        for (auto p : vertices) {
            left=std::min(left,p.x); top=std::min(top,p.y);
            end=std::max(end,p.x); low=std::max(low,p.y);
        }
        // Four subpixel tests along the edge avoid stair steps on depth boundaries.
        stamp(left,top,end,low,color,distance,[&](float x,float y) {
            const auto contains = [&](float a,float b) {
                bool inside=false;
                Point previous=*(vertices.end()-1);
                for (Point current : vertices) {
                    if ((previous.y>b)!=(current.y>b) &&
                        a < current.x + (previous.x-current.x)*(b-current.y)/(previous.y-current.y))
                        inside=!inside;
                    previous=current;
                }
                return inside;
            };
            return .25f * (contains(x-.125f,y-.125f)+contains(x+.125f,y-.125f)+
                           contains(x-.125f,y+.125f)+contains(x+.125f,y+.125f));
        });
    }

    void write(const std::filesystem::path& stem) const {
        auto rgb_file = stem, depth_file = stem;
        rgb_file += ".ppm";
        depth_file += ".pgm";
        std::ofstream rgb(rgb_file, std::ios::binary), z(depth_file, std::ios::binary);
        rgb << "P6\n" << width << " " << height << "\n255\n";
        z << "P5\n" << width << " " << height << "\n255\n";
        std::vector<char> row(Size(width) * 3);
        std::vector<char> depths(Size(width), 0);
        for (int y=0;y<height;++y) {
            for (int x=0;x<width;++x) {
                const Size i=Size(y)*width+x;
                const float vignette = 1-.19f * clamp(sq((x+.5f)/width*2-1)+sq((y+.5f)/height*2-1));
                const float grain = (random(static_cast<unsigned>(i)+2345)-.5f)*1.5f;
                const Color c=image[i]*vignette;
                const auto encode = [&](float value) { return char(unsigned(std::clamp(value+grain,0.f,255.f)+.5f)); };
                row[x*3]=encode(c.r); row[x*3+1]=encode(c.g); row[x*3+2]=encode(c.b);
                depths[x]=char(unsigned(clamp(depth[i])*255.f+.5f));
            }
            rgb.write(row.data(),std::streamsize(row.size()));
            z.write(depths.data(),std::streamsize(depths.size()));
        }
        if (!rgb || !z) throw std::runtime_error("Cannot write Prism scene.");
    }
};

void sky(Canvas& canvas, Color zenith, Color haze, Point light, Color halo, float amount, unsigned seed) {
    for (int y=0; y<height; ++y) {
        const float sy = y * .5f;
        const float height_mix = smooth(0,bottom*.82f,sy);
        const Color column = blend(zenith,haze,height_mix);
        const float cloud_angle = (sy+61)*.028f;
        const float cloud_thickness = noise(cloud_angle,seed)-.47f;
        for (int x=0; x<width; ++x) {
            const float sx = x*.5f;
            const float d = sq((sx-light.x)/410.f)+sq((sy-light.y)/245.f);
            float halo_mix = std::exp(-d*1.2f) * amount;
            float cloud = std::max(0.f,cloud_thickness)*noise(sx*.006f+cloud_angle,seed+92);
            canvas.at(x,y) = blend(column,halo,halo_mix) + halo*(cloud*.12f*height_mix);
        }
    }
}

void stars(Canvas& c, unsigned seed, float horizon, int count, Color tone) {
    for (int i=0; i<count; ++i) {
        const float x=right*random(seed+i*11), y=horizon*random(seed+i*11+1);
        const float strength=sq(random(seed+i*11+3));
        const float radius=.25f+strength*.8f;
        c.glow(x,y,radius*2.6f,radius*2.6f,tone,.75f*strength);
        if (strength>.72f) c.oval(x,y,radius*.55f,radius*.55f,blend(0x35445a,tone,strength*.62f),.07f);
        if (strength>.992f) {
            c.line({x-3,y},{x+3,y},.35f,0x718299,.07f);
            c.line({x,y-4},{x,y+4},.35f,0x879caf,.07f);
        }
    }
}

void mountain(Canvas& c, unsigned seed, float base, float strength, float cadence, Color hue,
              Color shadow, Color snow, float distance, float peakX=0, float peak=0) {
    for (int x = 0; x < width; ++x) {
        const float p = .5f*x;
        const auto ridge_height = [&](float a) {
            const float summit = peak * std::max(0.f, 1-std::abs(a-peakX)/215.f);
            return base - strength*ridges(a*cadence,seed) - summit;
        };
        const float top = ridge_height(p);
        const float slope = (ridge_height(p+9)-ridge_height(p-9)) / 18;
        const float front_slope = noise(p*.011f,seed+61)-.5f;
        const int start = std::max(0,int(top*2));
        for (int y=start; y<height; ++y) {
            const float d=y*.5f-top;
            const float contour = y*.5f-base;
            const float erosion = (noise((p+contour*.67f)*.035f,seed+110)-.5f)*
                                  (.5f+noise((p-contour*.81f)*.019f,seed+147));
            const float face = std::lerp(slope,front_slope,smooth(8,61,d));
            const float lit = clamp(.56f + face*.62f + erosion*.33f);
            const float f = lit * (1-smooth(25,285,d)*.45f);
            Color material = blend(shadow,hue,f);
            const float ice = 1 - smooth(0,78,y*.5f-292+front_slope*95+erosion*43);
            if (ice>0) material = blend(material,snow,ice * (.37f+.44f*lit));
            c.paint(x,y,material,clamp(d*2+.6f),distance);
        }
    }
}

void pine(Canvas& c,float x,float y,float h, Color shade, float z,unsigned seed) {
    const float lean = (random(seed)-.5f) * h*.09f;
    c.line({x,y},{x+lean,y-h},std::max(.3f,h*.011f),shade,z);
    for (int level=1;level<=10;++level) {
        const float f=float(level)/11;
        const float spread=h*f*(.14f+.10f*random(seed+level));
        const float cy=y-h+h*f;
        const float cx=x+lean*(1-f);
        c.polygon({{cx,cy-h*.10f},{cx-spread,cy+h*.15f},{cx-spread*.32f,cy+h*.109f},
                   {cx+spread*.23f,cy+h*.143f},{cx+spread*1.08f,cy+h*.154f}},shade,z);
    }
}

void waterfront(Canvas& c, float edge, Color tint, Color shadow) {
    for (int y=int(edge*2);y<height;++y) {
        const float ly=y*.5f-edge;
        const float f=ly/(bottom-edge);
        const float varying = (noise(ly*.19f,57)-.5f) * (4+28*f);
        const int reflected=std::clamp(int((edge-ly*.85f+varying)*2),0,int(edge*2)-1);
        for (int x=0;x<width;++x) {
            const float q = noise(x*.008f+ly*1.27f,591);
            const int rx = std::clamp(x+int((q-.5f)*(6+43*f)),0,width-1);
            const Color reflection = c.at(rx,reflected);
            const auto color = blend(blend(reflection,tint,.22f),shadow,.40f+.54f*f);
            c.paint(x,y,color*(.88f+.29f*q),1,.50f+.39f*f);
        }
    }
}

void skyline(Canvas& c, float base, float height_scale, unsigned seed, Color high, Color low, float z) {
    unsigned building=0;
    for (float x=-30;x<right;) {
        const unsigned q=seed+(++building)*73;
        const float w=18+random(q)*44;
        const float tower=(random(q+1)>.84f)?44.f:0.f;
        const float h=height_scale*(.24f+.76f*sq(random(q+2)))+tower;
        const float roof=base-h;
        const Color front=blend(low,high,.19f+.45f*random(q+3));
        c.polygon({{x,roof+4},{x+w*.20f,roof},{x+w,roof},{x+w,base+2},{x,base+2}},front,z);
        c.polygon({{x,roof+4},{x+w*.20f,roof},{x+w*.20f,base+2},{x,base+2}},blend(front,low,.6f),z);
        c.line({x+w*.29f,roof+.6f},{x+w*.99f,roof+.6f},.32f,high,z);
        if (tower) {
            c.line({x+w*.61f,roof},{x+w*.61f,roof-19},.68f,high,z);
            c.glow(x+w*.61f,roof-19,5,5,0xe35f65,.84f);
        }
        const float sep=4.4f+random(q+4)*2.f;
        for (int i=0;float(i)*sep<w*.73f;++i) {
            for (int j=0;sep*j+12<h;++j) {
                const float lit=random(q+5+i*31+j*57);
                if (lit<.69f) continue;
                const float cx=x+w*.25f+sep*i,cy=roof+7+sep*j;
                c.line({cx,cy},{cx+1.1f,cy},.63f+lit*.24f,
                       blend(front,lit>.83f?0xf7bc8c:0x68c6ed,.33f+.45f*lit),z);
            }
        }
        x+=w+2.0f+random(q+6)*5;
    }
}

void bayside(Canvas& c) {
    sky(c,0x070c24,0x243b60,{817,350},0xa487b8,.58f,209);
    stars(c,411,330,460,0xc3dfff);
    c.glow(1050,209,220,174,0x7b9aef,.30f);
    c.oval(1050,209,23,23,0xb4d2f1,.08f);
    mountain(c,82,435,107,.012f,0x263352,0x151a37,0x68789c,.18f);
    skyline(c,437,110,283,0x435a7c,0x122340,.27f);
    skyline(c,446,82,165,0x426a91,0x0b152e,.35f);
    c.line({0,446},{1280,446},1.5f,0x4c688e,.36f);
    waterfront(c,448,0x141a45,0x090d1a);
    // Concrete railing and slanted quay, then a rear-view R34-inspired silhouette.
    c.polygon({{0,532},{405,496},{1280,557},{1280,720},{0,720}},0x151a24,.78f);
    c.polygon({{0,564},{401,513},{1280,574},{1280,720},{0,720}},0x1d2330,.82f);
    c.line({0,535},{414,496},2.5f,0x63748a,.84f);
    c.line({414,496},{1280,557},2.5f,0x63748a,.84f);
    for (int i=0;i<18;++i) {
        const float x=i*79.f;
        const float y=x<410?535-.093f*x:496+.071f*(x-410);
        c.line({x,y},{x,y+18},2,0x151e2c,.84f);
    }
    constexpr float z=.91f;
    c.glow(822,645,296,51,0x081023,.97f);
    c.oval(825,640,216,12,0x0a101d,z);
    c.polygon({{668,632},{669,584},{694,541},{733,527},{792,501},{908,502},{953,520},
               {985,547},{1010,556},{1028,596},{1019,632},{980,647},{712,646}},0x0a1931,z);
    c.polygon({{694,545},{733,529},{792,505},{905,506},{953,527},{986,551},{942,563},{720,558}},0x28548c,z);
    c.polygon({{755,531},{796,509},{904,510},{945,527},{926,540},{793,544}},0x152539,z);
    c.polygon({{764,528},{798,512},{904,513},{934,526},{923,530},{796,535}},0x496788,z);
    c.polygon({{704,552},{984,553},{1014,573},{1012,608},{991,629},{693,625},{680,602},{685,572}},0x224e87,z);
    c.polygon({{707,565},{995,562},{1007,577},{996,600},{699,601},{685,582}},0x0e1e35,z);
    c.polygon({{694,603},{997,605},{984,625},{709,630}},0x1c4076,z);
    c.polygon({{706,629},{983,628},{970,639},{711,639}},0x0b1320,z);
    c.line({703,603},{991,604},.8f,0x668ac1,z);
    c.line({704,553},{981,553},.7f,0x6b91c5,z);
    for (float x : {724.f,756.f,944.f,977.f}) {
        c.glow(x,581,35,21,0xd5525e,.19f);
        c.oval(x,582,12,11,0x9d3143,z);
        c.oval(x,581,10,8.9f,0xf66e6c,z);
        c.oval(x,582,6.45f,5.5f,0x6a253f,z);
        c.glow(x,580,11,10,0xffd3a8,.48f);
        c.glow(x+6,649,74,9,0xe45168,.18f);
    }
    c.polygon({{809,606},{882,606},{882,619},{809,619}},0x91a4ba,z);
    c.line({816,611},{844,611},.65f,0x24374d,z);
    c.line({854,611},{874,611},.65f,0x24374d,z);
    c.polygon({{706,525},{715,521},{723,521},{723,545},{713,546}},0x223b67,z);
    c.polygon({{943,522},{951,521},{963,524},{952,547},{945,546}},0x233e69,z);
    c.polygon({{690,518},{774,513},{980,516},{988,523},{699,526}},0x3d6ca3,z);
    c.line({692,518},{973,517},.8f,0x7294bd,z);
}

void ronin(Canvas& c) {
    sky(c,0x21182c,0x6e3445,{606,375},0xf49e79,.69f,824);
    c.glow(607,295,218,201,0xfea070,.33f);
    c.oval(607,295,93,93,0xeca487,.09f);
    const std::array<Color,4> tones{0x70495c,0x624257,0x423043,0x282538};
    for (unsigned i=0;i<tones.size();++i)
        mountain(c,680+i*117,466+i*24.f,98,.0084f,tones[i],blend(tones[i],0x241a2f,.61f),
                 blend(tones[i],0xf2b38f,.18f),.20f+i*.11f);
    c.polygon({{0,554},{382,548},{576,513},{790,510},{996,548},{1280,568},{1280,720},{0,720}},
              0x2c2532,.70f);
    c.polygon({{346,720},{575,513},{789,513},{945,720}},0x53404c,.75f);
    c.polygon({{460,720},{592,517},{778,517},{825,720}},0x674b54,.76f);
    const float z=.80f;
    c.polygon({{462,540},{485,535},{514,235},{492,232}},0x2a1e2c,z);
    c.polygon({{766,536},{789,540},{757,232},{734,235}},0x2a1e2c,z);
    c.line({500,245},{470,525},1.2f,0x94535b,z);
    c.line({744,245},{778,525},1.2f,0x94535b,z);
    c.polygon({{428,229},{472,222},{545,234},{701,234},{768,223},{817,227},{808,242},
               {778,246},{754,254},{484,254},{466,246},{437,246}},0x311d2b,z);
    c.polygon({{414,218},{458,218},{527,226},{710,227},{777,216},{830,211},{824,228},{783,237},
               {466,239},{423,232}},0x3a2635,z);
    c.line({439,221},{524,228},.8f,0xcb8271,z);
    c.line({711,229},{816,215},.8f,0xcb8271,z);
    c.polygon({{452,290},{799,289},{808,303},{454,306}},0x51283a,z);
    c.polygon({{608,254},{639,254},{638,295},{607,295}},0x652d3d,z);
    c.polygon({{615,259},{633,259},{632,281},{615,281}},0xa86363,z);
    // Backlit traveler at the end of the path.
    constexpr float near=.89f;
    c.line({647,533},{646,579},5.0f,0x211d2a,near);
    c.line({675,533},{674,578},4.8f,0x211d2a,near);
    c.polygon({{633,461},{647,441},{671,440},{692,457},{683,495},{689,539},{665,546},{638,539},{640,495}},
              0x2b2334,near);
    c.polygon({{645,447},{658,433},{674,446},{672,466},{654,471}},0x4a3544,near);
    c.polygon({{624,440},{650,413},{677,413},{702,438},{668,447}},0x201b29,near);
    c.polygon({{628,436},{651,414},{675,414},{694,434},{670,438}},0x503a47,near);
    c.line({626,438},{693,437},1,0xd99981,near);
    c.line({654,511},{708,440},2.4f,0x1d1a27,near);
    c.line({677,480},{705,444},.7f,0xca9a88,near);
    c.polygon({{644,467},{654,471},{653,495},{645,505}},0x6b3e4d,near);
    for (unsigned i=0;i<53;++i) {
        const float sx=right*random(102+i*5), sy=577+151*random(103+i*5);
        if (std::abs(sx-650)<140) continue;
        const auto h=18+64*random(104+i*5);
        c.line({sx,sy},{sx+h*.15f,sy-h},.75f,0x282332,.86f);
        c.line({sx+4,sy},{sx+h*.35f,sy-h*.51f},.8f,0x211d2c,.86f);
    }
}

void event_horizon(Canvas& c) {
    sky(c,0x080a16,0x151426,{775,344},0x6b3b69,.27f,37);
    stars(c,981,720,1600,0xc5d8f9);
    // Dust and two offset arcs of the disk. The near arc crosses the shadow.
    constexpr float xc=745,yc=353,theta=-.176f,depth=.23f;
    const float cs=std::cos(theta), sn=std::sin(theta);
    for (int y=0;y<height;++y) {
        for (int x=0;x<width;++x) {
            const float vx=x*.5f-xc,vy=y*.5f-yc;
            const float u=cs*vx+sn*vy,v=-sn*vx+cs*vy;
            const float d=std::sqrt(u*u+v*v);
            const float r=std::sqrt(u*u+sq(v/.245f));
            const float near=v>0?1.f:0.f;
            const float angular=std::atan2(v,u);
            const float plasma=.56f+.44f*std::sin(angular*3.4f+r*.041f);
            const float bands=.67f+.23f*std::cos(r*.19f)+.10f*std::sin(r*.73f);
            const float ring=smooth(143,165,r)*(1-smooth(185,367,r))*bands;
            const float rim=std::exp(-std::abs(d-124)*.13f);
            const float lens=std::sqrt(u*u+sq((v+39)/.8f));
            const float warped=std::exp(-std::abs(lens-159)*.073f)*
                (1-smooth(-14,5,v))*smooth(-213,-74,v);
            const float glow=std::exp(-std::abs(d-124)*.026f);
            const float disk=ring*(.25f + plasma*.75f)*(.44f+near*.47f);
            c.paint(x,y,0xa5445d,glow*.26f,-1);
            if(d>122) c.paint(x,y,0xd69a82,warped*.75f,depth);
            c.paint(x,y,0x090816,1-smooth(121.8f,123.1f,d),depth);
            c.paint(x,y,blend(0x9e4667,0xffd9a1,plasma*.82f),rim*(.32f+plasma*.59f),depth);
            if(d>124||near) {
                c.paint(x,y,0xb34664,disk*.73f,depth+.07f);
                c.paint(x,y,0xf8ceab,disk*.54f,depth+.07f);
            }
        }
    }
    // Near moon at the edge of frame.
    for (int y=1050;y<height;++y) {
        for (int x=0;x<width/2;++x) {
            const float ux=(x*.5f-176)/256,uy=(y*.5f-811)/256;
            const float d=std::sqrt(ux*ux+uy*uy);
            if(d>1.12f) continue;
            const float f=std::sqrt(clamp(1-d*d));
            const float lit=clamp(.15f+.58f*ux-.58f*uy-f*.47f);
            const float texture=noise(ux*51+uy*67,83)*noise(ux*101-uy*48,12);
            c.paint(x,y,0x514166,.32f*(1-smooth(.995f,1.1f,d)),-1);
            c.paint(x,y,blend(0x0f1328,0x615478,lit*.67f+.2f*texture),
                    1-smooth(.998f,1.001f,d),.76f);
        }
    }
}

void silent_summit(Canvas& c) {
    sky(c,0x0a1830,0x34476c,{872,280},0xbaccdb,.53f,209);
    stars(c,283,252,380,0xd8eaff);
    c.glow(919,222,127,121,0xa9d6fe,.31f);
    c.oval(919,222,19,19,0xbfdbf0,.08f);
    mountain(c,63,423,102,.0102f,0x7889a4,0x3d5275,0xabbfd7,.19f,472,142);
    mountain(c,57,489,144,.0133f,0x96b0c9,0x466584,0xdeeff5,.31f,665,205);
    mountain(c,24,562,100,.0091f,0x577a9f,0x314963,0xaec5d8,.46f,970,105);
    mountain(c,103,585,111,.0101f,0x384c6e,0x1a2b4a,0x567792,.56f,257,83);
    c.polygon({{0,615},{330,592},{579,621},{846,610},{1280,572},{1280,720},{0,720}},0x2d405d,.77f);
    c.polygon({{0,664},{375,640},{661,676},{942,642},{1280,638},{1280,720},{0,720}},0x1e2e4b,.84f);
    for (unsigned i=0;i<65;++i) {
        const float x=random(97+i*19)*right;
        const float s=std::abs((x-640)/640);
        const float y=bottom-65*random(98+i*19)+random(99+i*19)*24;
        pine(c,x,y,(10+50*sq(random(100+i*19)))*(s*.65f+.40f),
             blend(0x131d32,0x223b55,random(101+i*19)),.87f,468+i);
    }
    pine(c,1124,730,202,0x111e33,.94f,31);
    pine(c,1195,756,159,0x101c2f,.95f,1931);
    pine(c,74,738,151,0x111a2d,.94f,71);
}

void building_facades(Canvas& c) {
    c.polygon({{0,23},{297,142},{394,209},{529,481},{0,675}},0x171d39,.79f);
    c.polygon({{1280,13},{1068,144},{880,218},{757,493},{1280,692}},0x231a32,.82f);
    c.polygon({{0,45},{232,155},{302,211},{403,502},{0,664}},0x1a2642,.87f);
    c.polygon({{1280,10},{1080,143},{977,198},{905,523},{1280,668}},0x24223a,.89f);
    c.polygon({{0,104},{134,177},{211,296},{324,533},{0,675}},0x20283e,.93f);
    c.polygon({{1280,54},{1173,114},{1134,228},{1060,569},{1280,693}},0x2c233b,.94f);
    for (int i=0;i<5;++i) {
        const float h=i*64.f;
        c.line({0,144+h},{339-h*.045f,293+h*.64f},1.2f,0x4d4a69,.83f);
        c.line({1280,146+h},{942+h*.35f,284+h*.71f},1.f,0x715168,.85f);
    }
    for (unsigned i=0;i<56;++i) {
        const bool l=i<28;
        const float v=random(202+i*51), r=random(204+i*51), hz=random(206+i*51);
        const float x=l?std::lerp(13.f,364.f,v):std::lerp(927.f,1266.f,v);
        const float y=std::lerp(240.f+v*73,508.f+v*24,r);
        const float sz=2.5f+6.f*hz, rise=4+14*hz;
        const auto color=blend(l?0x4baec2:0xc45f9e,0xbcc7dd,hz*.58f);
        c.glow(x,y,sz*2.9f,rise*1.9f,color,.38f);
        c.polygon({{x-sz,y-rise},{x+sz,y-rise*.72f},{x+sz,y+rise*.7f},{x-sz,y+rise}},color,.90f);
    }
    c.glow(228,354,104,151,0x579fb8,.44f);
    c.polygon({{198,268},{257,296},{261,408},{198,398}},0x274f74,.94f);
    c.line({203,284},{247,305},1.2f,0x83dbea,.94f);
    c.line({248,306},{251,396},1.2f,0x83dbea,.94f);
    c.line({251,396},{208,384},1.2f,0x83dbea,.94f);
    c.line({208,384},{203,284},1.2f,0x83dbea,.94f);
    for (int i=0;i<3;++i) {
        c.line({213,304.f+22*i},{239,314.f+22*i},2.2f,0x97eaf1,.94f);
        c.line({219,312.f+22*i},{219,324.f+22*i},1.5f,0xabf0f0,.94f);
    }
    c.glow(1085,360,126,142,0xea6d95,.39f);
    c.polygon({{1040,298},{1105,271},{1121,380},{1049,397}},0x73415e,.93f);
    c.line({1049,304},{1095,287},1.6f,0xe992b0,.93f);
    c.line({1095,287},{1105,366},1.6f,0xe992b0,.93f);
    c.line({1105,366},{1057,383},1.6f,0xe992b0,.93f);
    c.line({1057,383},{1049,304},1.6f,0xe992b0,.93f);
    c.oval(1078,336,13,14,0xe3a6c9,.93f);
    c.oval(1080,334,10,11,0x603657,.93f);
}

void neon_district(Canvas& c) {
    sky(c,0x141b31,0x413451,{650,443},0xa269a1,.49f,271);
    stars(c,156,277,145,0xbad2ee);
    skyline(c,507,269,191,0x7b5887,0x26344e,.28f);
    skyline(c,513,145,582,0x49688d,0x192642,.40f);
    c.glow(641,481,212,94,0x946998,.41f);
    for(int y=930;y<height;++y) {
        const float ly=y*.5f-465;
        const float z=ly/255;
        for(int x=0;x<width;++x) {
            const float sx=x*.5f;
            const float warp=15*noise(ly*.11f,269);
            const float cn=.57f*std::exp(-sq((sx-(641-1.57f*ly)+warp)/(15+53*z)));
            const float pk=.51f*std::exp(-sq((sx-(672+1.46f*ly)-warp)/(16+66*z)));
            const float ripples=.18f+.67f*sq(noise(ly*.43f+sx*.014f,99));
            Color co=blend(0x2f304a,0x17182e,z);
            co=blend(co,0x5cc6d7,cn*ripples);
            co=blend(co,0xfa88ac,pk*ripples);
            c.paint(x,y,co,1,.43f+.43f*z);
        }
    }
    building_facades(c);
    c.line({2,663},{556,475},3,0x33394c,.76f);
    c.line({1278,679},{725,475},3,0x463752,.76f);
    for (int i=0;i<8;++i) {
        const float y=485+4.f*i*i,x=641+2.2f*i;
        c.line({x,y},{x+1.6f*i,y+3+2.f*i},.8f+.09f*i,0x665674,.49f+.047f*i);
    }
}

void emberfall(Canvas& c) {
    sky(c,0x1d1429,0x392331,{551,440},0xb45e58,.59f,105);
    stars(c,345,362,215,0xe9bca5);
    const std::array<Color,4> strata{0x533549,0x4c2c3d,0x34283c,0x262334};
    for (unsigned i=0;i<strata.size();++i)
        mountain(c,715+i*112,548+22.f*i,143,.0083f,strata[i],blend(strata[i],0x231a2a,.66f),0x844e57,
                 .18f+i*.12f,511+35.f*i,i==0?148.f:i==1?86.f:0);
    c.glow(574,502,240,124,0xb9544b,.36f);
    for(int y=962;y<height;++y) {
        const float ly=y*.5f;
        const float z=clamp((ly-481) / 239);
        const float center=565+514*std::pow(z,1.55f)-143*std::sin(z*5.75f);
        const float river_radius=(5+87*z*z)*(.85f+.28f*noise(z*27,79));
        for(int x=0;x<width;++x) {
            const float distance=std::abs(x*.5f-center) / river_radius;
            if(distance>2.6f) continue;
            const float streak=noise(ly*.17f+x*.018f,868)+.30f*noise(ly*.49f,431);
            const Color flame=blend(0x7c293c,0xf1ad69,smooth(.3f,1.45f,streak)*(1-distance*.23f));
            c.paint(x,y,0xa74645,.46f*(1-smooth(.92f,2.6f,distance)),-1);
            c.paint(x,y,flame,1-smooth(.88f,1.04f,distance),.51f+.39f*z);
        }
    }
    c.polygon({{0,606},{147,571},{252,604},{351,664},{402,720},{0,720}},0x181b2b,.89f);
    c.polygon({{0,622},{146,586},{244,613},{301,652},{174,640},{121,651},{0,680}},0x2c2839,.89f);
    c.polygon({{1280,607},{1204,582},{1147,598},{1123,649},{1100,720},{1280,720}},0x1e1c2c,.92f);
    c.polygon({{1280,612},{1204,587},{1154,599},{1139,632},{1206,611},{1280,644}},0x3e2a3b,.92f);
    for(unsigned i=0;i<139;++i) {
        const float age=random(2702+i*43);
        const float x=510+(random(2703+i*43)-.5f)*450;
        const float y=346+274*random(2704+i*43);
        if(age<.45f) continue;
        const Color hue=blend(0xb44c53,0xf3bb77,sq(age));
        c.glow(x,y,2.8f+age*3,2.8f+age*3,hue,.54f*age);
        if(age>.86f) c.oval(x,y,age,age,hue,.67f);
    }
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 2) throw std::runtime_error("Usage: prism-scenes <scratch-output-directory>");
    const std::filesystem::path directory = argv[1];
    std::filesystem::create_directories(directory);
    struct Scene { const char* name; void (*render)(Canvas&); };
    const std::array scenes{
        Scene{"Bayside", bayside}, Scene{"Ronin", ronin},
        Scene{"Event Horizon", event_horizon}, Scene{"Silent Summit", silent_summit},
        Scene{"Neon District", neon_district}, Scene{"Emberfall", emberfall},
    };
    for (const auto& scene : scenes) {
        Canvas canvas;
        scene.render(canvas);
        canvas.write(directory / scene.name);
    }
}
