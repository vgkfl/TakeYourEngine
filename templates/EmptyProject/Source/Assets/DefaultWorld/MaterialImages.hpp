#pragma once
#include <RenderEcs/include/Support/tye/render_ecs/MaterialImages.hpp>
#ifdef TYE_RENDER_ECS_MATERIAL_IMAGE_VIEW
#define TYE_TEMPLATE_MATERIAL_IMAGE_VIEW 1
#endif
namespace workspace {
using tye::render_ecs::MaterialImageResource;
using tye::render_ecs::MaterialImage;
using tye::render_ecs::MaterialImageStamp;
using tye::render_ecs::MaterialImageValues;
using tye::render_ecs::MaterialImageStamps;
using tye::render_ecs::ImageStamps;
using tye::render_ecs::ImageViews;
using tye::render_ecs::MaterialImageBindings;
#ifdef TYE_RENDER_ECS_MATERIAL_IMAGE_VIEW
using tye::render_ecs::CopyPreparedImage;
#endif
}
