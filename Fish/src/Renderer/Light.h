#pragma once

#include "glm/glm.hpp"

#include <cstdint>

namespace Fish {
	// 一个方向光。三个量都是世界空间、线性颜色。
	// direction 是光的传播方向(从上往下照是 (0,-1,0)),shader 里取反得到指向光源的 L。
	struct Light
	{
		glm::vec3 direction = glm::vec3(-0.57735f);
		glm::vec3 color     = glm::vec3(1.0f);   // 强度已经乘进来
		glm::vec3 ambient   = glm::vec3(0.10f);
	};

	// 点光上限。所有点光都投影,这个数同时决定 UBO 数组和 cube 阴影图数组的长度。
	inline constexpr uint32_t k_MaxPointLights = 4;

	// 一个点光。color 的强度已经乘进来(单位:1 m 处等于同色方向光);
	// radius 既是照亮半径也是 cube 阴影的 far。
	struct PointLight
	{
		glm::vec3 position = glm::vec3(0.0f);
		glm::vec3 color    = glm::vec3(1.0f);
		float     radius   = 10.0f;
	};
}
