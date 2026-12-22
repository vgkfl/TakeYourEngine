#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include "Scene.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <stdexcept>

namespace {
void Check(bool success) {
    if (!success) throw std::runtime_error(SDL_GetError());
}

struct Vec {
    float x, y, z;
    Vec operator+(Vec v) const { return {x+v.x, y+v.y, z+v.z}; }
    Vec operator*(float k) const { return {x*k,y*k,z*k}; }
    float Dot(Vec v) const { return x*v.x + y*v.y + z*v.z; }
    Vec Cross(Vec v) const { return {y*v.z-z*v.y,z*v.x-x*v.z,x*v.y-y*v.x}; }
};

Vec Rotate(const TyeTransformTrsV3& pose, Vec v) {
    const auto q = pose.Rotation;
    const Vec axis{q.X,q.Y,q.Z};
    return v + axis.Cross(v*q.W + axis.Cross(v))*2;
}

// Orthographic diagnostic view for the standard project's cube recipe only.
void Draw(SDL_Renderer* renderer, const SceneSnapshot& scene, float yaw) {
    int width, height;
    Check(SDL_GetRenderOutputSize(renderer,&width,&height));
    const float scale = std::min(width/4.5f,height/3.0f);
    const Vec right{std::cos(yaw),0,-std::sin(yaw)};
    const Vec front{.94f*std::sin(yaw),.342f,.94f*std::cos(yaw)};
    const auto up = front.Cross(right);
    struct Face { float depth; std::array<SDL_Vertex,4> vertices; };
    std::vector<Face> faces;
    for (const auto& cube : scene.cubes) {
        const Vec center{cube.Position.X,cube.Position.Y,cube.Position.Z};
        const auto transform = [&](Vec v) {
            return center + Rotate(cube,{v.x*cube.Scale.X,v.y*cube.Scale.Y,v.z*cube.Scale.Z});
        };
        constexpr Vec normals[]{{1,0,0},{-1,0,0},{0,1,0},{0,-1,0},{0,0,1},{0,0,-1}};
        for (const auto normal : normals) {
            const auto n = Rotate(cube,normal);
            if (front.Dot(n) <= 0) continue;
            const Vec u = normal.x ? Vec{0,1,0} : Vec{1,0,0};
            const auto v = normal.Cross(u);
            std::array<float,3> irradiance{.16f,.16f,.16f};
            for (const auto& [pose,light] : scene.lights) {
                if (!light.Enabled) continue;
                const float factor = std::max(0.f,n.Dot(Rotate(pose,{0,0,1}))) * light.Intensity;
                for (int i=0;i<3;++i) irradiance[i] += factor * light.Color[i];
            }
            const auto color = [&](int i) {
                return std::sqrt(std::clamp(scene.color[i]*irradiance[i],0.f,1.f));
            };
            Face face{front.Dot(transform(normal*.5f)),{}};
            for (int i=0;i<4;++i) {
                const auto p = transform(normal*.5f + u*((i==1 || i==2)?.5f:-.5f) + v*(i>=2?.5f:-.5f));
                face.vertices[i] = {{width*.5f + right.Dot(p)*scale,height*.5f - up.Dot(p)*scale},
                                    {color(0),color(1),color(2),1},{}};
            }
            faces.push_back(face);
        }
    }
    std::sort(faces.begin(),faces.end(),[](const auto& a,const auto& b){return a.depth<b.depth;});
    std::vector<SDL_Vertex> triangles;
    triangles.reserve(faces.size()*6);
    for (const auto& face : faces)
        for (int index : {0,1,2,0,2,3}) triangles.push_back(face.vertices[index]);
    Check(SDL_SetRenderDrawColor(renderer,24,29,38,255));
    Check(SDL_RenderClear(renderer));
    if (!triangles.empty()) Check(SDL_RenderGeometry(renderer,nullptr,triangles.data(),
                                                      int(triangles.size()),nullptr,0));
}

void VerifyPixels(SDL_Renderer* renderer) {
    std::unique_ptr<SDL_Surface,decltype(&SDL_DestroySurface)> frame(
        SDL_RenderReadPixels(renderer,nullptr),SDL_DestroySurface);
    Check(bool(frame));
    for (int side : {-1,0,1}) {
        Uint8 r,g,b,a;
        const int x = frame->w/2 + side*int(std::min(frame->w/4.5f,frame->h/3.f));
        Check(SDL_ReadSurfacePixel(frame.get(),x,frame->h/2,&r,&g,&b,&a));
        const bool background = r==24 && g==29 && b==38;
        if (background != (side==0)) throw std::runtime_error("Expected two visible cubes with space between");
    }
}

void Run(const SceneSnapshot& scene, bool check) {
    Check(SDL_Init(SDL_INIT_VIDEO));
    struct Cleanup { ~Cleanup(){SDL_Quit();} } cleanup;
    std::unique_ptr<SDL_Window,decltype(&SDL_DestroyWindow)> window(
        SDL_CreateWindow("TYE | EmptyProject | Drag to orbit",900,540,
            SDL_WINDOW_HIGH_PIXEL_DENSITY | SDL_WINDOW_RESIZABLE | (check ? SDL_WINDOW_HIDDEN : 0)),
        SDL_DestroyWindow);
    Check(bool(window));
    std::unique_ptr<SDL_Renderer,decltype(&SDL_DestroyRenderer)> renderer(
        SDL_CreateRenderer(window.get(),nullptr),SDL_DestroyRenderer);
    Check(bool(renderer));
    float yaw = 0;
    for (int frame=0;;++frame) {
        Draw(renderer.get(),scene,yaw);
        if (check) VerifyPixels(renderer.get());
        Check(SDL_RenderPresent(renderer.get()));
        if (check) {
            if (frame==1) {
                if (yaw == 0) throw std::runtime_error("Pointer drag was not consumed");
                std::printf("video=%s renderer=%s entities=%u cubes=%zu lights=%zu frames=2\n",
                    SDL_GetCurrentVideoDriver(), SDL_GetRendererName(renderer.get()), scene.entities,
                    scene.cubes.size(),scene.lights.size());
                return;
            }
            SDL_Event drag{};
            drag.type=SDL_EVENT_MOUSE_MOTION;
            drag.motion.state=SDL_BUTTON_LMASK;
            drag.motion.xrel=24;
            Check(SDL_PushEvent(&drag));
        }
        SDL_Event e;
        if (!check) Check(SDL_WaitEvent(&e));
        else Check(SDL_PollEvent(&e));
        do {
            if (e.type==SDL_EVENT_QUIT || e.type==SDL_EVENT_WINDOW_CLOSE_REQUESTED ||
                (e.type==SDL_EVENT_KEY_DOWN && e.key.key==SDLK_ESCAPE)) {
                if (check) throw std::runtime_error("Window closed during check");
                return;
            }
            if (e.type==SDL_EVENT_MOUSE_MOTION && (e.motion.state & SDL_BUTTON_LMASK))
                yaw += .01f*e.motion.xrel;
        } while (SDL_PollEvent(&e));
    }
}
} // namespace

int main(int argc, char** argv) try {
    const bool check = argc==3 && std::string_view(argv[2])=="--check";
    if (argc!=2 && !check) throw std::runtime_error("Usage: tye_desktop_scene <Source/Assets> [--check]");
    auto scene = LoadScene(std::filesystem::path(std::u8string_view(
        reinterpret_cast<const char8_t*>(argv[1]),std::strlen(argv[1]))));
    if (check && (scene.entities!=3 || scene.cubes.size()!=2 || scene.lights.size()!=1))
        throw std::runtime_error("Unexpected EmptyProject content");
    Run(scene,check);
    return 0;
} catch (const std::exception& error) {
    std::fprintf(stderr,"desktop_scene: %s\n",error.what());
    return 1;
}
