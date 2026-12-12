#pragma once
#include "UdpMultiplexTransport.hpp"
#include <array>
#include <functional>
#include <memory>
class CandidateNetwork;

void runWebcamCodecMesh(CandidateNetwork& network,std::array<std::unique_ptr<jam2::application::UdpMultiplexTransport>,4>& peers,
    const std::array<quint64,4>& ids,const std::function<void()>& pump,const std::function<void()>& audio,
    const std::function<void()>& checkAudio);
