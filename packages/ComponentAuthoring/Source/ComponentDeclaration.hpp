#pragma once
#ifndef TYE_ECS_COMPONENT_CATALOG
#define TYE_ECS_COMPONENT_CATALOG(Types, Definition)
#endif
// Adapter-owned authoring tags. Normal compilation has no registration side effects.
#ifndef TYE_ECS_COMPONENT
#define TYE_ECS_COMPONENT(Type, StableName, Version, ...)
#endif
#ifndef TYE_ECS_MARKER
#define TYE_ECS_MARKER(Type, StableName, Version, ...)
#endif
#ifndef TYE_ECS_TAG
#define TYE_ECS_TAG(Type, StableName, Version, ...)
#endif
#ifndef TYE_ECS_LAYER
#define TYE_ECS_LAYER(Type, StableName, Version, ...)
#endif
#ifndef TYE_ECS_COMPONENT_READONLY
#define TYE_ECS_COMPONENT_READONLY(Type, ...)
#endif
#ifndef TYE_ECS_COMPONENT_TRANSIENT
#define TYE_ECS_COMPONENT_TRANSIENT(Type, ...)
#endif
