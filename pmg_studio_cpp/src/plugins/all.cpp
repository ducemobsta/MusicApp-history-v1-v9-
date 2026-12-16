// The registry's plugin list, in the original ALL order.
#include "pmg/plugins/all.h"

namespace pmg::dsp {

#define PMG_PLUGINS(X) \
    X(nebula) X(albedo) X(sylph) X(coilsnake) X(wheelhouse) X(pluckstring) X(boom808) X(tunesmith) \
    X(rotary) X(autowah) X(trancegate) X(soulgrand) X(subforge) X(traplayer) X(cantador) X(funktalk) X(voxcoder) X(ampstack) X(tremolab) X(wahlab) X(verity) X(citrine) X(soulchop) X(sfplayer) X(kitsmith) \
    X(chordsmith) X(arpsmith) X(groovesmith) X(riffsmith) X(brushkit) X(nightroom) \
    X(voxlyra) X(aether) X(valence) X(soulrack) X(stringaling) X(riffstudio)

#define PMG_DECL(n) std::unique_ptr<Plugin> make_##n();
PMG_PLUGINS(PMG_DECL)
#undef PMG_DECL

std::vector<std::unique_ptr<Plugin>> make_all() {
    std::vector<std::unique_ptr<Plugin>> v;
#define PMG_ADD(n) v.push_back(make_##n());
    PMG_PLUGINS(PMG_ADD)
#undef PMG_ADD
    return v;
}

}  // namespace pmg::dsp
