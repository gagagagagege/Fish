#include "Layer3D.h"
#include "LayerField.h"
#include "LayerTown.h"
#include "Core/EntryPoint.h"

// 编译期场景选择:Demo3D = 3 个 cube,Field = 10k 实例的 baseline,
// Town = 多网格多贴图的街区。
enum class Scene { Demo3D, Field, Town };
constexpr Scene k_Scene = Scene::Town;

class Playground : public Fish::Application
{
public:
	Playground()
	{
		switch (k_Scene) {
		case Scene::Demo3D: PushLayer(new Layer3D());  break;
		case Scene::Field:  PushLayer(new LayerField()); break;
		case Scene::Town:   PushLayer(new LayerTown());  break;
		}
	}
	~Playground() = default;
};

Fish::Application* Fish::CreateApplication()
{
	return new Playground;
}
