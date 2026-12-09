#include "Layer3D.h"
#include "LayerField.h"
#include "Core/EntryPoint.h"

// 编译期场景选择:false = 3 个 cube 的 demo,true = 10k 实例的测试场。
// 测试场只用来测数字,画面不追求好看。
constexpr bool k_UseFieldScene = true;

class Playground : public Fish::Application
{
public:
	Playground()
	{
		if constexpr (k_UseFieldScene)
			PushLayer(new LayerField());
		else
			PushLayer(new Layer3D());
	}
	~Playground() = default;
};

Fish::Application* Fish::CreateApplication()
{
	return new Playground;
}
