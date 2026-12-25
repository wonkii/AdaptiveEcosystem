// Run from the Unreal project directory. Build as standalone C++17 with optimization.
#include "../../Source/AdaptiveEcosystem/AI/Policy/R10/EcoR10DemoMap.h"
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>

using namespace EcoR10;

static std::string Read(const std::string& path)
{
    std::ifstream file(path, std::ios::binary);
    if (!file) throw std::runtime_error(path);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

static double Median(std::vector<double> values)
{
    std::sort(values.begin(), values.end());
    return values[values.size()/2];
}

int main()
{
    FWorldConfig config;
    config.Seed = 12345;
    std::string error;
    if (!LoadSpeciesTable(Read("EcoBrains/R10/species.txt"), config.Species, &error))
        throw std::runtime_error(error);
    std::vector<FBrain> models(config.Species.size());
    std::vector<const FBrain*> brains;
    for (size_t k = 0; k < models.size(); ++k)
    {
        const auto bytes = Read("EcoBrains/R10/" + config.Species[k].Id + ".r10brain");
        if (!LoadBrain(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size(), models[k], &error))
            throw std::runtime_error(error);
        brains.push_back(&models[k]);
    }
    EcoR10Demo::FR10Scan scan;
    scan.W = scan.H = 150;
    scan.CellM = 2;
    const int cells = scan.W * scan.H;
    scan.Ground.assign(cells, 0);
    scan.WaterSurf.assign(cells, NAN);
    for (int i = 0; i < cells / 4; ++i) scan.WaterSurf[i] = 2;
    scan.Block.assign(cells, 0);
    scan.Canopy.assign(cells, 0);
    scan.Rock.assign(cells, 0);
    scan.Bush.assign(cells, 0);
    EcoR10Demo::FR10MapCounts counts;
    if (!EcoR10Demo::BuildLayers(scan, config.Seed, 4, config.Map, counts, &error))
        throw std::runtime_error(error);

    std::cout << "slots,initial_alive,full_ms,grid_ms\n";
    for (int slots : {32, 128, 512, 1024})
    {
        config.Roster.clear();
        for (int k = 0; k < static_cast<int>(models.size()); ++k)
            config.Roster.push_back({k, slots / static_cast<int>(models.size()), slots / static_cast<int>(models.size())});
        FWorld worlds[2];
        for (auto& world : worlds)
            if (!world.Init(config, &error)) throw std::runtime_error(error);
        const auto initial = std::count(worlds[0].Alive.begin(), worlds[0].Alive.end(), 1);
        std::vector<float> obs[2];
        std::vector<int> actions[2];
        std::vector<double> times[2];
        for (int step = 0; step < 22; ++step)
        {
            for (int pass = 0; pass < 2; ++pass)
            {
                const int mode = (pass + step) % 2;
                auto& world = worlds[mode];
                EcoSpatialV3::FMeasure measure;
                world.Observe(obs[mode], mode != 0, &measure);
                if (step >= 3) times[mode].push_back(measure.Milliseconds);
                DecideActions(world, brains, obs[mode], config.Seed, world.Decisions, actions[mode]);
            }
            if (std::memcmp(obs[0].data(), obs[1].data(), obs[0].size()*sizeof(float)) || actions[0] != actions[1])
                throw std::runtime_error("parity mismatch: slots=" + std::to_string(slots) + " step=" + std::to_string(step));
            for (int mode = 0; mode < 2; ++mode) worlds[mode].Step(actions[mode].data());
        }
        std::cout << slots << ',' << initial << ',' << Median(times[0]) << ',' << Median(times[1]) << std::endl;
    }
}
