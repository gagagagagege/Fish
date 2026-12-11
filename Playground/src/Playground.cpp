#include "LayerArena.h"
#include "Core/EntryPoint.h"

class Playground : public Fish::Application
{
public:
	Playground()
	{
		PushLayer(new LayerArena());
	}
	~Playground() = default;
};

Fish::Application* Fish::CreateApplication()
{
	return new Playground;
}
