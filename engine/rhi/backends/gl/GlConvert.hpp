#pragma once

#include <glad/gl.h>

#include "engine/rhi/Rhi.hpp"

// rhi-enum → GL-enum converters, implemented in GlDeviceBase.cpp and
// shared by both backends. Declared ONCE here — re-declaring them
// per subclass .cpp would be a silent signature-drift hazard.
// Backend-internal header (includes glad).
namespace rhi {

u32 glVertexFormatComponents(VertexFormat format);
u32 glVertexFormatType(VertexFormat format); // not GL_FLOAT = normalized
GLenum glToTopology(PrimitiveTopology topology);
GLenum glToCompare(CompareFunc func);

} // namespace rhi
