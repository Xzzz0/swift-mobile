// the c interface the rust core uses to signalsmith stretch (vendored, mit):
// tempo and key moved apart for a whole mix, one interleaved stereo stream
// at a time.

#include "signalsmith-stretch.h"

#include <cstddef>

namespace {

// channel-major indexing into an interleaved buffer, as the library reads it
struct Interleaved {
    float *data;
    int channels;

    struct Channel {
        float *data;
        int channel;
        int channels;
        float &operator[](std::size_t frame) const { return data[frame * channels + channel]; }
    };

    Channel operator[](std::size_t channel) const { return {data, int(channel), channels}; }
};

} // namespace

struct swift_stretch {
    signalsmith::stretch::SignalsmithStretch<float> stretch;
    int channels;
};

extern "C" {

swift_stretch *swift_stretch_create(int channels, float sample_rate)
{
    auto *handle = new swift_stretch;
    handle->channels = channels;
    handle->stretch.presetDefault(channels, sample_rate);
    return handle;
}

void swift_stretch_destroy(swift_stretch *handle)
{
    delete handle;
}

std::size_t swift_stretch_input_latency(const swift_stretch *handle)
{
    return std::size_t(handle->stretch.inputLatency());
}

std::size_t swift_stretch_output_latency(const swift_stretch *handle)
{
    return std::size_t(handle->stretch.outputLatency());
}

void swift_stretch_set_transpose(swift_stretch *handle, float factor)
{
    handle->stretch.setTransposeFactor(factor);
}

void swift_stretch_seek(swift_stretch *handle, float *input, std::size_t frames, double rate)
{
    handle->stretch.seek(Interleaved {input, handle->channels}, int(frames), rate);
}

void swift_stretch_process(swift_stretch *handle, float *input, std::size_t input_frames,
                              float *output, std::size_t output_frames)
{
    handle->stretch.process(Interleaved {input, handle->channels}, int(input_frames),
                            Interleaved {output, handle->channels}, int(output_frames));
}

} // extern "C"
