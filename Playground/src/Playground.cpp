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
		// 默认跑 HZB 场景(1/2/3 格棋子铺满);FS_SCENE=arena 回到原 arena 场景。
		const char* scene = std::getenv("FS_SCENE");
		if (scene != nullptr && std::strcmp(scene, "arena") == 0)
			PushLayer(new LayerArena());
		else
			PushLayer(new LayerArenaPacked());
	}
	~Playground() = default;
};

Fish::Application* Fish::CreateApplication()
{
	return new Playground;
}
