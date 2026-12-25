#include "LayerArena.h"
#include "LayerArenaPacked.h"
#include "Core/EntryPoint.h"

#include <cstdlib>
#include <cstring>

class Playground : public Fish::Application
{
public:
	Playground()
	{
		// 默认跑 1 万实例的高精度棋子 arena(带相机巡游);FS_SCENE=packed 回到旧的 packed HZB 场景。
		const char* scene = std::getenv("FS_SCENE");
		if (scene != nullptr && std::strcmp(scene, "packed") == 0)
			PushLayer(new LayerArenaPacked());
		else
			PushLayer(new LayerArena());
	}
	~Playground() = default;
};

Fish::Application* Fish::CreateApplication()
{
	return new Playground;
}
