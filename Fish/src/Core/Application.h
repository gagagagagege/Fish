#pragma once
#include "macro.h"
#include"Window.h"
#include"../Event/ApplicationEvent.h"
#include"LayerStack.h"
#include"ImGui/ImGuiLayer.h"
#include"Timestep.h"

namespace Fish {
	class /*FS_API*/ Application {
	public:
		Application();
		virtual ~Application();
		
		void run();
		
		void OnEvent(Event& e);

		void PushLayer(Layer* layer);
		void PushOverlay(Layer* layer);

		Window& GetWindow() { return *m_Window; }
		static Application& Get() { return *Instance; }
	private:
		bool OnWindowClose(WindowCloseEvent& e);

		bool OnWindowResize(WindowResizeEvent& e);

	private:
		bool m_Running = true;
		// 只给诊断事件用:区分"最小化"和"普通 resize"。
		bool m_WindowMinimized = false;
		std::unique_ptr<Window> m_Window;
		// 原来没初始化。ImGui 层暂时不建(见 Application.cpp 的 OPENGL 遗留),
		// run() 里靠判空跳过。
		ImGuiLayer* m_ImGuiLayer = nullptr;
		static Application* Instance;
		LayerStack m_LayerStack;
		float m_LastFrameTime = 0.0f;
	};
	Application* CreateApplication();//undefined
}