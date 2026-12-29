#version 460
// banjo-dk ubo=0x0 ssbo=0x0 tex=1
// Port 1866 (TAA): the new history back into the scene's target (its alpha is the game's, and not written).
layout(binding = 0) uniform sampler2D t_new;  // point
layout(location = 0) noperspective in vec2 v0;
layout(location = 0) out vec3 o;
void main() { o = texture(t_new, v0).rgb; }
