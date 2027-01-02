#pragma once

#include "consts.h"
#include "buffered_queue_spsc.h"
#include "field_vis.h"
#include <sq_matrix.h>
#include "weird_hacks.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdint>
#include <condition_variable>
#include <execution>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <span>
#include <thread>
#ifdef _M_X64
#include <immintrin.h>
#endif
#include <vector>
#include <queue>
#include <stack>

#include "allocator.h"

#define is_variable_timestep // uncomment to push it working again...

using current_float_t = float;

using namespace std;
using point = dixelu::point<current_float_t, 2>;

namespace _____type_desc
{
auto p_zero = [&](current_float_t t, const point& x) -> point { return point(); };
auto d_zero = [&](current_float_t t, current_float_t x) -> current_float_t { return 0.; };
}

using p_lambda = std::function<point(current_float_t, const point&)>;
using d_lambda = std::function<current_float_t(current_float_t, current_float_t)>;

#define _x(p) ((p)[0])
#define _y(p) ((p)[1])
#define _z(p) ((p)[2])

namespace grav_eq_utils
{
inline bool point_in_square(const point& lb_sq, const point& rt_sq, const point& p_pos)
{
	point center = (rt_sq + lb_sq) * 0.5f;
	current_float_t width = (_x(rt_sq) - _x(lb_sq)) * 0.5f;
	return (abs(_x(center) - _x(p_pos)) < width) && (abs(_y(center) - _y(p_pos)) < width);
}
constexpr current_float_t epsilon = 5e-3;
constexpr current_float_t pi = 3.14159265358979323846f;

// Two-dimensional Wendland C2 kernel with compact support r < h.
// Its normalization scales as h^-2, and its vanishing central gradient avoids
// the pairing instability encouraged by kernels with a finite gradient at r=0.
inline current_float_t pressure_core(current_float_t r, current_float_t h)
{
	if (h <= 0 || r < 0 || r >= h)
		return 0.;
	const current_float_t q = r / h;
	const current_float_t one_minus_q = 1.f - q;
	const current_float_t one_minus_q2 = one_minus_q * one_minus_q;
	return (7.f / pi) * one_minus_q2 * one_minus_q2 *
		(1.f + 4.f * q) / (h * h);
}
inline current_float_t pressure_core(const point& r, current_float_t h)
{
	return pressure_core(std::sqrt(r.get_norm2()), h);
}
inline point pressure_core_gradient(const point& r, current_float_t h)
{
	const auto r2 = r.get_norm2();
	const auto h2 = h * h;
	if (h <= 0.f || r2 <= 0.f || r2 >= h2)
		return {};
	const auto t = 1.f - std::sqrt(r2) / h;
	return r * ((-140.f / pi) * t * t * t / (h2 * h2));
}
inline current_float_t inverse_pressure_core(current_float_t d, current_float_t h)
{
	if (h <= 0 || d >= pressure_core(0.f, h))
		return 0.f;
	if (d <= 0)
		return h;

	current_float_t lower = 0.f;
	current_float_t upper = h;
	for (int iteration = 0; iteration < 24; iteration++)
	{
		const current_float_t middle = (lower + upper) * 0.5f;
		if (pressure_core(middle, h) > d)
			lower = middle;
		else
			upper = middle;
	}
	return (lower + upper) * 0.5f;
}

inline current_float_t get_pressure(current_float_t density, current_float_t energy, current_float_t polytropic_coef, current_float_t heat_capacity)
{
	current_float_t ideal_term = (heat_capacity - 1) * density * (std::max)(energy, grav_eq_utils::epsilon);
	current_float_t polytropic = 0.1f * std::pow(std::abs(density), polytropic_coef);
	return (std::max)(ideal_term + polytropic, grav_eq_utils::epsilon);
}
};

inline void draw_smooth_circle(const float x, const float y, const float r, const float value, const float dvalue, const float dangle)
{
	float begin = grav_eq_utils::pressure_core(0, r);
	for (float val = begin; val > 0.005f; val /= dvalue)
	{

		float rad = grav_eq_utils::inverse_pressure_core(val, r);

		auto [pr, pg, pb] = get_color(val * value);

		glColor4f(pr, pg, pb, 0.025f);

		glBegin(GL_POLYGON);

		for (float i = 0.f; i < 360.f; i += dangle)
			glVertex2f(rad * cos(ANGTORAD(i)) + x, rad * sin(ANGTORAD(i)) + y);

		glEnd();

	}
}

struct particle
{
	// Includes the particle itself. A larger two-dimensional stencil reduces
	// visible lattice locking and gives the pressure estimate useful support.
	static constexpr int desired_amount_of_interactions = 24;
	int interactions_count;
	point position;
	point velocity;
	point acceleration;
	current_float_t mass;
	current_float_t radius;
	current_float_t energy;
#ifdef is_variable_timestep
	current_float_t cfl_time;
#endif
	particle(point position = {0.f, 0.f}, point velocity = {0.f, 0.f}, point acceleration = {0.f, 0.f}, current_float_t part_mass = 0., current_float_t radius = 0., current_float_t energy = 0., int amount_of_interactions = 1
#ifdef is_variable_timestep
		, current_float_t cfl_time = 10
#endif
	) :
		position(position), velocity(velocity), mass(part_mass), radius(radius), energy(energy), acceleration(acceleration), interactions_count(amount_of_interactions)
#ifdef is_variable_timestep
		, cfl_time(cfl_time)
#endif
	{
	}
	inline bool operator==(const particle& prt) const
	{
		using namespace grav_eq_utils;
		return ((position - prt.position).get_norm2() == 0) && ((velocity - prt.velocity).get_norm2() == 0);
	}
	//inverse to operator-
	inline particle operator+(const particle& prt) const
	{
		current_float_t ratio = mass / (prt.mass + mass);
		current_float_t aratio = 1. - ratio;
		return particle(
			ratio * position + aratio * prt.position,
			ratio * velocity + aratio * prt.velocity,
			ratio * acceleration + aratio * prt.acceleration,
			prt.mass + mass,
			sqrt(radius * radius + prt.radius * prt.radius),
			energy + prt.energy,
			interactions_count + prt.interactions_count
#ifdef is_variable_timestep
			, (std::min)(cfl_time, prt.cfl_time)
#endif
		);
	}
	//inverse to operator+
	/*
	inline particle operator-(const particle& prt) const {
		current_float_t ratio = mass / (mass - prt.mass);
		return particle(
			ratio * (position - prt.position) + prt.position,
			ratio * (velocity - prt.velocity) + prt.velocity,
			ratio * (acceleration - prt.acceleration) + prt.acceleration,
			mass - prt.mass,
			sqrt(radius * radius - prt.radius * prt.radius),
			energy - prt.energy,
			interactions_count - prt.interactions_count
#ifdef is_variable_timestep
			, cfl_time
#endif
		);
	}*/
	inline particle operator+=(const particle& prt)
	{
		return ((*this) = (*this) + prt);
	}
	/*inline particle operator-=(const particle& prt) {
		return ((*this) = (*this) - prt);
	}*/
};


namespace draw_type
{
enum class dt
{
	density, energy, x_speed, y_speed, x_acceleration, y_acceleration
};
}


struct node
{
	enum positioning
	{
		leftbottom = 0, lefttop = 1, righttop = 2, rightbottom = 3, null = 4
	};
	int particles_count_in_subtrees = 0;
	uint32_t spatial_index = (std::numeric_limits<uint32_t>::max)();
	uint32_t spatial_end = 0; // Half-open leaf range in depth-first order.
	particle mass_center;
	// Only the worker owning a task root writes its completed leaf prefix.
	// The next tree starts with zero progress, even when reusing storage.
	std::atomic<uint32_t> visited_end{0};
	node* children[4]{};
	point leftbottom_corner;
	point righttop_corner;

	node* get(positioning quadrant) const
	{
		return children[quadrant];
	}
};

using vecnode = std::vector<node*>;

// Preorder lets an accepted Barnes-Hut cell skip its entire subtree in one
// jump. The force pass needs only these fields, not the full pointer tree.
struct gravity_tree
{
	static constexpr current_float_t grav_const = 0.001f;
	static constexpr current_float_t error_edge_squared = 0.05f;
	static constexpr current_float_t epsilon_squared =
		grav_eq_utils::epsilon * grav_eq_utils::epsilon;

	struct cell
	{
		point position;
		current_float_t radius;
		current_float_t scaled_mass;
		current_float_t open_distance_squared;
		uint32_t end;
	};
	std::vector<cell> cells;

	void append(node* source, vecnode& leaves)
	{
		const size_t index = cells.size();
		const particle& p = source->mass_center;
		const bool internal = source->particles_count_in_subtrees != 0;
		const point diagonal = source->righttop_corner - source->leftbottom_corner;
		cells.push_back({p.position, p.radius, grav_const * p.mass,
			internal ? 0.5f * diagonal.get_norm2() / error_edge_squared : -1.f, 0});
		source->spatial_index = static_cast<uint32_t>(leaves.size());
		if (internal)
		{
			// Match the old LIFO traversal order, including the summation order.
			for (int i = node::rightbottom; i >= node::leftbottom; --i)
				if (node* child = source->get(static_cast<node::positioning>(i)))
					append(child, leaves);
		}
		else
			leaves.push_back(source);
		source->spatial_end = static_cast<uint32_t>(leaves.size());
		cells[index].end = static_cast<uint32_t>(cells.size());
	}

	static point acceleration(point delta, current_float_t distance_squared,
		current_float_t radii, current_float_t scaled_mass)
	{
		const auto softening = (std::max)(0.5f * radii, grav_eq_utils::epsilon);
		const auto softened = distance_squared + softening * softening;
		return delta * (scaled_mass / (softened * std::sqrt(softened)));
	}

	point force(const particle& target) const
	{
		point sum;
		for (uint32_t i = 0; i < cells.size();)
		{
			const cell& c = cells[i];
			const point delta = c.position - target.position;
			const auto r2 = delta.get_norm2();
			if (r2 <= c.open_distance_squared)
			{
				++i;
				continue;
			}
			if (r2 >= epsilon_squared)
				sum += acceleration(delta, r2, target.radius + c.radius, c.scaled_mass);
			i = c.end;
		}
		return sum;
	}

	static constexpr int batch_size = 8;
	void force_batch(node* const* targets, point* results) const
	{
#ifdef _M_X64
		static const bool has_avx = IsProcessorFeaturePresent(PF_AVX_INSTRUCTIONS_AVAILABLE);
		if (has_avx)
			return force_avx(targets, results);
#endif
		for (int lane = 0; lane < batch_size; ++lane)
			results[lane] = force(targets[lane]->mass_center);
	}

#ifdef _M_X64
	// Eight nearby targets share a walk, but each tests the opening criterion
	// independently. Only a split decision needs a saved mask. Lanes that
	// accepted the parent must not also accumulate its descendants.
	__declspec(noinline) void force_avx(node* const* targets, point* results) const
	{
		float xs[batch_size], ys[batch_size], radii[batch_size];
		for (int lane = 0; lane < batch_size; ++lane)
		{
			const auto& p = targets[lane]->mass_center;
			xs[lane] = p.position[0];
			ys[lane] = p.position[1];
			radii[lane] = p.radius;
		}
		const __m256 x = _mm256_loadu_ps(xs), y = _mm256_loadu_ps(ys), h = _mm256_loadu_ps(radii);
		__m256 ax = _mm256_setzero_ps(), ay = _mm256_setzero_ps();
		__m256 active = _mm256_cmp_ps(ax, ax, _CMP_EQ_OQ);
		// Every split strictly reduces the number of active lanes.
		struct split { __m256 mask; uint32_t end; };
		split stack[batch_size - 1];
		int depth = 0;
		for (uint32_t i = 0; i < cells.size();)
		{
			const cell& source = cells[i];
			const __m256 dx = _mm256_sub_ps(_mm256_set1_ps(source.position[0]), x);
			const __m256 dy = _mm256_sub_ps(_mm256_set1_ps(source.position[1]), y);
			const __m256 r2 = _mm256_add_ps(_mm256_mul_ps(dx, dx), _mm256_mul_ps(dy, dy));
			const __m256 open = _mm256_and_ps(active,
				_mm256_cmp_ps(r2, _mm256_set1_ps(source.open_distance_squared), _CMP_LE_OQ));
			const __m256 accept = _mm256_andnot_ps(open, active);
			if (_mm256_movemask_ps(accept) != 0)
			{
				const __m256 soft = _mm256_max_ps(_mm256_set1_ps(grav_eq_utils::epsilon),
					_mm256_mul_ps(_mm256_set1_ps(0.5f), _mm256_add_ps(h, _mm256_set1_ps(source.radius))));
				const __m256 dist = _mm256_add_ps(r2, _mm256_mul_ps(soft, soft));
				const __m256 scale = _mm256_div_ps(_mm256_set1_ps(source.scaled_mass),
					_mm256_mul_ps(dist, _mm256_sqrt_ps(dist)));
				const __m256 valid = _mm256_and_ps(accept, _mm256_cmp_ps(r2, _mm256_set1_ps(epsilon_squared), _CMP_GE_OQ));
				const __m256 weight = _mm256_and_ps(scale, valid);
				ax = _mm256_add_ps(ax, _mm256_mul_ps(dx, weight));
				ay = _mm256_add_ps(ay, _mm256_mul_ps(dy, weight));
				if (!_mm256_movemask_ps(open))
				{
					i = source.end;
					while (depth && i == stack[depth - 1].end)
						active = stack[--depth].mask;
					continue;
				}
				stack[depth++] = {active, source.end};
				active = open;
			}
			++i;
		}
		float x_accel[batch_size], y_accel[batch_size];
		_mm256_storeu_ps(x_accel, ax);
		_mm256_storeu_ps(y_accel, ay);
		for (int lane = 0; lane < batch_size; ++lane)
			results[lane] = {x_accel[lane], y_accel[lane]};
		_mm256_zeroupper();
	}
#endif
};

struct sph_field
{
	struct sampled_field_grid
	{
		uint32_t cells_per_side = 1;
		uint32_t x_begin = 0;
		uint32_t y_begin = 0;
		uint32_t width = 0;
		uint32_t height = 0;
		current_float_t cell_size = 0.f;
		std::vector<current_float_t> values;

		inline current_float_t at(uint32_t x, uint32_t y) const
		{
			return values[static_cast<size_t>(y) * width + x];
		}
	};

	static constexpr uint32_t invalid_index =
		(std::numeric_limits<uint32_t>::max)();
	vecnode particle_nodes;
	std::vector<current_float_t> cached_densities;
	point domain_leftbottom = {0.f, 0.f};
	current_float_t domain_size = 0.f;

	inline sampled_field_grid sample_field_grid(
		draw_type::dt type,
		int requested_depth,
		uint32_t requested_x_begin = 0,
		uint32_t requested_x_end = invalid_index,
		uint32_t requested_y_begin = 0,
		uint32_t requested_y_end = invalid_index) const
	{
		// Keep the grid dyadic so a sample cell exactly matches a quadtree cell
		// at the same depth. 24 also keeps the cell count representable by the
		// coordinate encoding used by the neighbour grid.
		const int depth = (std::clamp)(requested_depth, 0, 24);
		const uint32_t cells_per_side = uint32_t{1} << depth;
		const uint32_t x_begin = (std::min)(
			requested_x_begin,
			cells_per_side);
		const uint32_t y_begin = (std::min)(
			requested_y_begin,
			cells_per_side);
		const uint32_t x_end = (std::min)(
			requested_x_end,
			cells_per_side);
		const uint32_t y_end = (std::min)(
			requested_y_end,
			cells_per_side);

		sampled_field_grid result;
		result.cells_per_side = cells_per_side;
		result.x_begin = x_begin;
		result.y_begin = y_begin;
		result.width = x_end > x_begin ? x_end - x_begin : 0;
		result.height = y_end > y_begin ? y_end - y_begin : 0;
		result.cell_size = domain_size / cells_per_side;
		result.values.assign(
			static_cast<size_t>(result.width) * result.height,
			0.f);
		if (!result.width || !result.height ||
			particle_nodes.empty() || domain_size <= 0.f)
			return result;

		auto first_sample_at_or_after = [&](current_float_t coordinate)
		{
			return static_cast<int64_t>(std::ceil(
				(coordinate - domain_leftbottom[0]) / result.cell_size -
				0.5f));
		};
		auto last_sample_at_or_before = [&](current_float_t coordinate)
		{
			return static_cast<int64_t>(std::floor(
				(coordinate - domain_leftbottom[0]) / result.cell_size -
				0.5f));
		};

		for (uint32_t particle_index = 0;
			particle_index < particle_nodes.size();
			particle_index++)
		{
			const particle& source =
				particle_nodes[particle_index]->mass_center;
			if (!(source.radius > 0.f) || !std::isfinite(source.radius))
				continue;

			current_float_t sampled_property = 1.f;
			if (type != draw_type::dt::density)
			{
				if (particle_index >= cached_densities.size() ||
					!(cached_densities[particle_index] > 0.f))
					continue;
				switch (type)
				{
					case draw_type::dt::energy:
						sampled_property = source.energy;
						break;
					case draw_type::dt::x_speed:
						sampled_property = source.velocity[0];
						break;
					case draw_type::dt::y_speed:
						sampled_property = source.velocity[1];
						break;
					case draw_type::dt::x_acceleration:
						sampled_property = source.acceleration[0];
						break;
					case draw_type::dt::y_acceleration:
						sampled_property = source.acceleration[1];
						break;
					default:
						break;
				}
			}

			const current_float_t coefficient =
				type == draw_type::dt::density ?
				source.mass :
				(source.mass / cached_densities[particle_index]) *
					sampled_property;
			if (coefficient == 0.f || !std::isfinite(coefficient))
				continue;

			const int64_t particle_x_begin = (std::max)(
				first_sample_at_or_after(
					source.position[0] - source.radius),
				static_cast<int64_t>(x_begin));
			const int64_t particle_x_end = (std::min)(
				last_sample_at_or_before(
					source.position[0] + source.radius) + 1,
				static_cast<int64_t>(x_end));

			// The domain is square, so the same origin and spacing apply to Y.
			const int64_t particle_y_begin = (std::max)(
				static_cast<int64_t>(std::ceil(
					(source.position[1] - source.radius -
						domain_leftbottom[1]) / result.cell_size - 0.5f)),
				static_cast<int64_t>(y_begin));
			const int64_t particle_y_end = (std::min)(
				static_cast<int64_t>(std::floor(
					(source.position[1] + source.radius -
						domain_leftbottom[1]) / result.cell_size - 0.5f)) + 1,
				static_cast<int64_t>(y_end));
			if (particle_x_begin >= particle_x_end ||
				particle_y_begin >= particle_y_end)
				continue;

			for (int64_t y = particle_y_begin; y < particle_y_end; y++)
			{
				const current_float_t sample_y = domain_leftbottom[1] +
					(static_cast<current_float_t>(y) + 0.5f) *
					result.cell_size;
				for (int64_t x = particle_x_begin; x < particle_x_end; x++)
				{
					const current_float_t sample_x = domain_leftbottom[0] +
						(static_cast<current_float_t>(x) + 0.5f) *
						result.cell_size;
					const current_float_t weight =
						grav_eq_utils::pressure_core(
							point{
								sample_x - source.position[0],
								sample_y - source.position[1]},
							source.radius);
					if (weight == 0.f)
						continue;
					result.values[
						static_cast<size_t>(y - y_begin) * result.width +
						static_cast<size_t>(x - x_begin)] +=
						coefficient * weight;
				}
			}
		}

		return result;
	}
};

struct sph_neighbor_grid : sph_field
{
	// Only occupied depths are queried. Keep the kernel inputs in cell
	// order to avoid chasing a node pointer for each candidate.
	struct grid_entry
	{
		point position;
		current_float_t radius;
		current_float_t mass;
		uint32_t index;
	};
	struct cell_range
	{
		uint64_t key;
		uint32_t begin, end;
	};
	struct level
	{
		uint32_t depth;
		current_float_t cell_size;
		current_float_t max_radius;
	};
	struct neighbor
	{
		uint32_t index;
		current_float_t weight;
	};
	struct row
	{
		uint32_t begin, end;
	};
	static constexpr uint32_t block_size = 256;
	struct alignas(64) block
	{
		uint32_t begin, end;
		std::vector<neighbor> neighbors;
	};
	struct fluid_state
	{
		point position;
		point velocity;
		current_float_t radius;
		current_float_t mass;
		current_float_t density;
		current_float_t energy;
		current_float_t pressure_over_density2;
		current_float_t sound_speed;
		current_float_t viscosity_speed;
	};

	static constexpr uint32_t max_depth = 20;
	gravity_tree gravity;
	std::vector<grid_entry> entries;
	std::vector<level> levels;
	std::vector<cell_range> cells;
	std::vector<uint32_t> hash_slots;
	std::vector<uint32_t> cell_indices;
	std::vector<block> blocks;
	std::vector<row> rows;
	std::vector<current_float_t> energy_factors;
	std::vector<fluid_state> fluid;

	static uint64_t make_key(uint32_t depth, uint32_t x, uint32_t y)
	{
		return (uint64_t{depth} << 48) | (uint64_t{x} << 24) | y;
	}

	static uint64_t mix_key(uint64_t value)
	{
		value ^= value >> 33;
		value *= UINT64_C(0xff51afd7ed558ccd);
		value ^= value >> 33;
		value *= UINT64_C(0xc4ceb9fe1a85ec53);
		value ^= value >> 33;
		return value;
	}

	size_t find_slot(uint64_t key) const
	{
		const size_t mask = hash_slots.size() - 1;
		size_t slot = static_cast<size_t>(mix_key(key)) & mask;
		while (hash_slots[slot] != invalid_index && cells[hash_slots[slot]].key != key)
			slot = (slot + 1) & mask;
		return slot;
	}

	static uint32_t coordinate(current_float_t value, const level& grid)
	{
		const auto last = static_cast<current_float_t>((1u << grid.depth) - 1);
		return static_cast<uint32_t>((std::clamp)(value / grid.cell_size, 0.f, last));
	}

	void build_cell_table()
	{
		const size_t count = particle_nodes.size();
		cells.clear();
		size_t slot_count = 8;
		while (slot_count < count * 2)
			slot_count *= 2;
		hash_slots.assign(slot_count, invalid_index);
		cell_indices.resize(count);
		current_float_t max_radii[max_depth + 1];
		std::fill_n(max_radii, max_depth + 1, -1.f);
		for (uint32_t i = 0; i < count; ++i)
		{
			const auto& p = particle_nodes[i]->mass_center;
			level grid{0, domain_size, 0.f};
			while (grid.depth < max_depth && grid.cell_size >= p.radius)
			{
				grid.cell_size *= 0.5f;
				++grid.depth;
			}
			max_radii[grid.depth] = (std::max)(max_radii[grid.depth], p.radius);
			const point local = p.position - domain_leftbottom;
			const auto key = make_key(grid.depth, coordinate(local[0], grid), coordinate(local[1], grid));
			auto& index = hash_slots[find_slot(key)];
			if (index == invalid_index)
			{
				index = static_cast<uint32_t>(cells.size());
				cells.push_back({key, 0, 0});
			}
			cell_indices[i] = index;
			++cells[index].end;
		}
		levels.clear();
		for (uint32_t depth = 0; depth <= max_depth; ++depth)
			if (max_radii[depth] >= 0.f)
				levels.push_back({depth, domain_size / (1u << depth), max_radii[depth]});

		// Convert the counts into write cursors, then fill in leaf order.
		uint32_t cursor = 0;
		for (auto& cell : cells)
		{
			const uint32_t size = cell.end;
			cell.end = cell.begin = cursor;
			cursor += size;
		}
		entries.resize(count);
		for (uint32_t i = 0; i < count; ++i)
		{
			const auto& p = particle_nodes[i]->mass_center;
			entries[cells[cell_indices[i]].end++] = {p.position, p.radius, p.mass, i};
		}
	}

	template<class Visitor>
	void visit_candidates(const particle& p, Visitor visit) const
	{
		const point local = p.position - domain_leftbottom;
		for (const auto& grid : levels)
		{
			// Density uses max(h_i, h_j), so a large particle must also
			// gather small particles several fine cells away.
			// Pad only the search box for rounding when shifting the origin.
			// The squared-distance test below remains exact at the cutoff.
			const auto reach = (std::max)(p.radius, grid.max_radius) +
				2.f * domain_size * (std::numeric_limits<current_float_t>::epsilon)();
			const auto x0 = coordinate(local[0] - reach, grid);
			const auto y0 = coordinate(local[1] - reach, grid);
			const auto x1 = coordinate(local[0] + reach, grid);
			const auto y1 = coordinate(local[1] + reach, grid);
			// A rare, very large support may cover millions of empty fine
			// cells. Scan the occupied cells of this depth in that case.
			if (uint64_t{x1 - x0 + 1} * (y1 - y0 + 1) > cells.size())
			{
				for (const auto& cell : cells)
					if ((cell.key >> 48) == grid.depth)
						for (uint32_t i = cell.begin; i < cell.end; ++i)
							visit(entries[i]);
				continue;
			}
			for (uint32_t y = y0; y <= y1; ++y)
				for (uint32_t x = x0; x <= x1; ++x)
				{
					const uint32_t index = hash_slots[find_slot(make_key(grid.depth, x, y))];
					if (index == invalid_index)
						continue;
					const auto& cell = cells[index];
					for (uint32_t i = cell.begin; i < cell.end; ++i)
						visit(entries[i]);
				}
		}
	}

	std::span<const neighbor> neighbors_of(uint32_t index) const
	{
		const auto [begin, end] = rows[index];
		return std::span<const neighbor>(blocks[index / block_size].neighbors)
			.subspan(begin, end - begin);
	}

	size_t neighbor_count() const
	{
		size_t count = 0;
		for (const auto& b : blocks)
			count += b.neighbors.size();
		return count;
	}

	template<class Function>
	void for_blocks(Function function)
	{
		if (blocks.size() <= 2)
			std::for_each(blocks.begin(), blocks.end(), function);
		else
			std::for_each(std::execution::par, blocks.begin(), blocks.end(), function);
	}

	void build_neighbor_graph(node* root, current_float_t heat_capacity, current_float_t polytropic_coef)
	{
		particle_nodes.clear();
		gravity.cells.clear();
		if (root && (root->particles_count_in_subtrees ||
			std::abs(root->mass_center.mass) > grav_eq_utils::epsilon))
		{
			const size_t leaves = static_cast<size_t>(root->particles_count_in_subtrees) + 1;
			particle_nodes.reserve(leaves);
			gravity.cells.reserve(leaves * 2);
			gravity.append(root, particle_nodes);
		}
		const auto count = static_cast<uint32_t>(particle_nodes.size());
		blocks.resize((count + block_size - 1) / block_size);
		rows.resize(count);
		cached_densities.resize(count);
		energy_factors.resize(count);
		fluid.resize(count);
		if (!count)
			return;

		domain_leftbottom = root->leftbottom_corner;
		domain_size = root->righttop_corner[0] - root->leftbottom_corner[0];
		build_cell_table();
		for (uint32_t i = 0; i < blocks.size(); ++i)
		{
			blocks[i].begin = i * block_size;
			blocks[i].end = (std::min)(count, (i + 1) * block_size);
		}

		// Each block owns complete rows. Evaluating both directions while
		// gathering avoids a global pair list and a serial scatter pass.
		for_blocks([&](block& b)
		{
			auto& edges = b.neighbors;
			const size_t length = b.end - b.begin;
			const size_t typical = length * particle::desired_amount_of_interactions;
			// Release the startup spike once support radii settle down.
			if (edges.capacity() > 4 * (std::max)(typical, edges.size()))
				std::vector<neighbor>().swap(edges);
			edges.clear();
			edges.reserve(typical);
			for (uint32_t i = b.begin; i < b.end; ++i)
			{
				const auto& p = particle_nodes[i]->mass_center;
				const auto begin = static_cast<uint32_t>(edges.size());
				current_float_t density = 0.f;
				visit_candidates(p, [&](const grid_entry& other)
				{
					const auto h = (std::max)(p.radius, other.radius);
					const auto r2 = (p.position - other.position).get_norm2();
					if (r2 > h * h)
						return;
					const auto weight = grav_eq_utils::pressure_core(std::sqrt(r2), h);
					edges.push_back({other.index, weight});
					density += other.mass * weight;
				});
				rows[i] = {begin, static_cast<uint32_t>(edges.size())};
				// Estimate the block's final size after a few nearby rows to
				// avoid copying a large vector repeatedly on dense steps.
				if (i == b.begin + 7 && length > 8)
				{
					const size_t estimate = edges.size() * length / 8;
					edges.reserve(estimate + estimate / 8);
				}
				cached_densities[i] = density;
				energy_factors[i] = (p.mass / density) * p.energy;
			}
		});

		// All densities must be complete before reading a neighbor's energy
		// factor. The equation of state and sound speeds are per particle.
		for_blocks([&](const block& b)
		{
			for (uint32_t i = b.begin; i < b.end; ++i)
			{
				current_float_t energy = 0.f;
				for (const auto& edge : neighbors_of(i))
					energy += energy_factors[edge.index] * edge.weight;
				const auto density = cached_densities[i];
				const auto pressure = grav_eq_utils::get_pressure(
					density, energy, polytropic_coef, heat_capacity);
				const auto sound = std::sqrt(polytropic_coef * pressure /
					(std::max)(density, grav_eq_utils::epsilon));
				// The viscosity limiter uses the original, unclamped density.
				const auto& p = particle_nodes[i]->mass_center;
				fluid[i] = {p.position, p.velocity, p.radius, p.mass, density, energy, pressure / (density * density), sound,
					density >= grav_eq_utils::epsilon ? sound :
						std::sqrt(polytropic_coef * pressure / density)};
			}
		});
	}

	void collect_neighbors(node* source, vecnode& results) const
	{
		results.clear();
		if (!source || source->particles_count_in_subtrees || source->spatial_index >= rows.size())
			return;
		for (const auto& edge : neighbors_of(source->spatial_index))
			results.push_back(particle_nodes[edge.index]);
	}

	current_float_t density_at(const node* source) const
	{
		return cached_densities[source->spatial_index];
	}

	current_float_t energy_at(const node* source) const
	{
		return fluid[source->spatial_index].energy;
	}
};

struct quad_tree
{
	using positioning = node::positioning;
	using node_buffer = buffered_queue_spsc<node, 1024, 512>;

	node* root_node;
	std::unique_ptr<node_buffer> node_storage = std::make_unique<node_buffer>();

	explicit quad_tree(current_float_t size)
	{
		root_node = &node_storage->emplace();
		root_node->leftbottom_corner = {-size * 0.5f, -size * 0.5f};
		root_node->righttop_corner = {size * 0.5f, size * 0.5f};
	}

	void swap(quad_tree& tree)
	{
		std::swap(root_node, tree.root_node);
		std::swap(node_storage, tree.node_storage);
	}

	// The builder owns the inactive buffer. Partition the previous step's
	// spatially ordered particles in place, then reduce each cell once.
	void build(node& cell, particle* begin, particle* end, int depth)
	{
		if (end - begin == 1 || depth == 100 ||
			std::all_of(begin + 1, end, [&](const particle& p) { return p.position == begin->position; }))
		{
			// The empty cell supplies the initial interaction count and CFL
			// ceiling, just as it did for incremental insertion.
			for (auto p = begin; p != end; ++p)
				cell.mass_center += *p;
			return;
		}

		const point lower = cell.leftbottom_corner;
		const point upper = cell.righttop_corner;
		point mid = (lower + upper) * 0.5f;
		// At adjacent floats the rounded midpoint can equal the lower
		// endpoint. A >= split must still separate the two coordinates.
		for (int axis = 0; axis < 2; ++axis)
			if (mid[axis] == lower[axis])
				mid[axis] = upper[axis];

		auto left = std::partition(begin, end, [&](const particle& p) { return p.position[0] >= mid[0]; });
		auto rt = std::partition(begin, left, [&](const particle& p) { return p.position[1] < mid[1]; });
		auto lb = std::partition(left, end, [&](const particle& p) { return p.position[1] >= mid[1]; });

		uint32_t leaves = 0;
		auto add_child = [&](positioning quadrant, particle* first, particle* last, point lo, point hi)
		{
			if (first == last)
				return;
			node* child = &node_storage->emplace();
			cell.children[quadrant] = child;
			// Use the exact partition boundaries. Reconstructing a corner by
			// adding half a width can round inward and drop a particle.
			child->leftbottom_corner = lo;
			child->righttop_corner = hi;
			build(*child, first, last, depth + 1);
			if (leaves == 0)
				cell.mass_center = child->mass_center;
			else
				cell.mass_center += child->mass_center;
			leaves += child->particles_count_in_subtrees + 1;
		};
		add_child(node::rightbottom, begin, rt, {mid[0], lower[1]}, {upper[0], mid[1]});
		add_child(node::righttop, rt, left, mid, upper);
		add_child(node::lefttop, left, lb, {lower[0], mid[1]}, {mid[0], upper[1]});
		add_child(node::leftbottom, lb, end, lower, mid);
		cell.particles_count_in_subtrees = leaves - 1;
	}

	void rebuild(std::vector<particle>& particles)
	{
		const auto lower = root_node->leftbottom_corner;
		const auto upper = root_node->righttop_corner;
		node_storage->clear();
		root_node = &node_storage->emplace();
		root_node->leftbottom_corner = lower;
		root_node->righttop_corner = upper;
		if (!particles.empty())
			build(*root_node, particles.data(), particles.data() + particles.size(), 0);
	}

	// Drawing visits nodes in the same depth-first order as gravity_tree::append.
	// A completed prefix cannot spill into the next disjoint task's leaf range.
	struct visit_cursor
	{
		uint32_t end = 0;

		bool advance(const node& cell)
		{
			end = (std::max)(end, cell.visited_end.load(std::memory_order_relaxed));
			return cell.spatial_end != 0 && cell.spatial_end <= end;
		}
	};

	inline void draw(int draw_level, const point& center, current_float_t side_size, float points_size, float value_decrimemnt,
		draw_type::dt type = draw_type::dt::density, bool extra_flare = false, bool edge_drawer = false, bool draw_points = false, bool extended_draw = false,
		bool show_visits = false)
	{
		visit_cursor visits;
		std::vector<pair<node*, int>> cur_nodes;
		cur_nodes.reserve(1000);
		pair<node*, int> cur_node = {root_node , 0};
		current_float_t size = (_x(root_node->righttop_corner) - _x(root_node->leftbottom_corner));
		auto relative_size = side_size / size;
		auto scale = BEG_RANGE / RANGE;
		while (true)
		{
			if (cur_node.first)
			{
				const bool visited = show_visits && visits.advance(*cur_node.first);
				if (cur_node.second < draw_level && cur_node.first->particles_count_in_subtrees)
				{
					for (node* child : cur_node.first->children)
						if (child)
							cur_nodes.push_back({child, cur_node.second + 1});
				}
				else
				{
					const auto& p = cur_node.first->mass_center;
					current_float_t particle_value = 0;
					auto position = (p.position * relative_size + center);
					switch (type)
					{
						case draw_type::dt::density:
							particle_value = p.mass / p.radius;
							break;
						case draw_type::dt::energy:
							particle_value = p.energy;
							break;
						case draw_type::dt::x_speed:
							particle_value = p.velocity[0];
							break;
						case draw_type::dt::y_speed:
							particle_value = p.velocity[1];
							break;
						case draw_type::dt::x_acceleration:
							particle_value = p.acceleration[0];
							break;
						case draw_type::dt::y_acceleration:
							particle_value = p.acceleration[1];
							break;
					}
					if (edge_drawer)
					{
						const point lb = cur_node.first->leftbottom_corner * relative_size + center;
						const point rt = cur_node.first->righttop_corner * relative_size + center;
						const auto width = cur_node.first->righttop_corner[0] - cur_node.first->leftbottom_corner[0];
						const auto ratio = width > 0.f ? p.radius * p.radius / (width * width) : 0.f;
						const auto [nr, ng, nb] = get_color(particle_value * ratio * value_decrimemnt);
						glBegin(GL_LINE_LOOP);
						glColor4f(nr, ng, nb, 1);
						glVertex2f(_x(lb), _y(lb));
						glVertex2f(_x(lb), _y(rt));
						glVertex2f(_x(rt), _y(rt));
						glVertex2f(_x(rt), _y(lb));
						glEnd();
					}
					// The extended mode is drawn as a sampled SPH grid by the
					// adapter. Keep this traversal only for optional quadtree-edge
					// and particle-point overlays.
					if (!extended_draw)
					{
						auto [pr, pg, pb] = get_color(particle_value * value_decrimemnt);
						auto a = (pr + pg + pb) * 0.15f;
						auto pointSize = (std::max)(1.f, p.radius * relative_size * scale);
						glPointSize(pointSize);
						glColor4f(pr, pg, pb, 0.05f + 0.05f * visited + a);
						glBegin(GL_POINTS);
						glVertex2f(_x(position), _y(position));
						glEnd();
					}

					if (draw_points)
					{
						glPointSize(points_size + extra_flare * points_size);
						glColor4f(0.5f + extra_flare * visited, 0.5f - extra_flare * visited, 0.5f + 0.5f * visited, 0.5f);
						glBegin(GL_POINTS);
						glVertex2f(_x(position), _y(position));
						glEnd();
					}
				}
			}
			if (cur_nodes.size())
			{
				cur_node = cur_nodes.back();
				cur_nodes.pop_back();
			}
			else
				break;
		}
	}
};

struct grav_eq_processor
{
	vecnode _subdivision_roots;
	const size_t num_of_threads = (std::max)(std::thread::hardware_concurrency(), 1u);
	current_float_t heat_capacity = 1.67f;
	current_float_t polytropic_coef = 1.67f;
	std::atomic<current_float_t> time_step{0.004f};
	current_float_t local_time_step = time_step.load();
	current_float_t total_time = 0.f;
	const current_float_t __size;
	quad_tree current, buffer;
	sph_neighbor_grid spatial_neighbors;
	std::vector<particle> next_particles;
	size_t rejected_particles = 0;
	std::mutex pre_swap;
	sph_field rendered_field;
	std::atomic<bool> flickering{false};
	std::mutex pause_mutex;
	std::condition_variable_any resumed;
	bool is_paused = true;
	std::jthread simulation_thread;

	grav_eq_processor(vector<particle> input, current_float_t size) :
		__size(size), current(size), buffer(size)
	{
		const auto lower = current.root_node->leftbottom_corner;
		const auto upper = current.root_node->righttop_corner;
		std::erase_if(input, [&](const particle& p) { return !(lower <= p.position && p.position <= upper); });
		current.rebuild(input);
	}

	static point grav_force(const particle& center, const particle& distant_prt)
	{
		const point delta = distant_prt.position - center.position;
		return gravity_tree::acceleration(delta, delta.get_norm2(),
			center.radius + distant_prt.radius, gravity_tree::grav_const * distant_prt.mass);
	}

	particle iterate_over_particle(uint32_t index, point gravity, current_float_t dt) const
	{
		constexpr current_float_t courant_number = 0.3f;
		constexpr current_float_t epsilon = grav_eq_utils::epsilon;
		const auto& grid = spatial_neighbors;
		const particle& p = grid.particle_nodes[index]->mass_center;
		const auto& state = grid.fluid[index];
		const auto density = grid.cached_densities[index];
		point dV;
		current_float_t dE = 0.f;
		current_float_t max_mu = 0.f;
		current_float_t nabla_velocity = 0.f;
		int interactions = 0;
		for (const auto& edge : grid.neighbors_of(index))
		{
			const auto j = edge.index;
			if (j == index)
				continue;

			const auto& other = grid.fluid[j];
			const point delta = p.position - other.position;
			const auto r2 = delta.get_norm2();
			const auto h = (p.radius + other.radius) * 0.5f;
			// Forces use the mean radius. Density and energy use the larger one.
			if (r2 > h * h)
				continue;
			++interactions;

			const point velocity = p.velocity - other.velocity;
			const auto product = velocity * delta;
			current_float_t viscosity = 0.f;
			if (product < 0.f)
			{
				const auto rho = std::abs((density + other.density) * 0.5f);
				const auto mu = (std::max)(h * product / (r2 + 0.02f * h * h),
					-(state.viscosity_speed + other.viscosity_speed));
				if (mu < 0.f && rho > epsilon)
				{
					const auto sound = (state.sound_speed + other.sound_speed) * 0.5f;
					viscosity = (std::min)((-0.5f * sound * mu + mu * mu) / rho, 1.f);
					max_mu = (std::max)(max_mu, -mu);
				}
			}
			const point gradient = grav_eq_utils::pressure_core_gradient(delta, h);
			const auto pressure = state.pressure_over_density2 + other.pressure_over_density2;
			const auto divergence = other.mass * velocity * gradient;
			nabla_velocity += divergence;
			dV += other.mass * (pressure + viscosity) * gradient;
			dE += divergence * (pressure + 0.5f * viscosity);
		}

		nabla_velocity = -nabla_velocity / (std::max)(density, epsilon);
		const point acceleration = gravity - dV;
		const auto minimum_radius = epsilon * __size * 0.1f;
		const auto resolved_length = (std::max)(p.radius, minimum_radius);
		const auto speed = (std::max)(std::sqrt(p.velocity.get_norm2()), epsilon);
		const auto gravity_time = courant_number * std::sqrt(resolved_length /
			(std::max)(std::sqrt(acceleration.get_norm2()), epsilon));
		const auto crossing_time = courant_number * p.radius / speed;
		const auto pressure_time = std::sqrt(p.radius / (std::max)(std::sqrt(dV.get_norm2()), epsilon));
		const auto signal_time = courant_number * p.radius / (std::max)(
			p.radius * std::abs(nabla_velocity) + state.sound_speed +
			1.2f * (state.sound_speed + max_mu), epsilon);

		// Symplectic Euler, with the same lagged interaction count for the
		// smoothing radius and the same CFL limits as the original integrator.
		particle result = p;
		result.energy += dt * dE;
		result.interactions_count = interactions;
		result.radius = (std::max)(minimum_radius, p.radius * 0.5f * (1.f + std::sqrt(
			static_cast<current_float_t>(particle::desired_amount_of_interactions) /
			(p.interactions_count + 1))));
		result.acceleration = acceleration;
		result.velocity += dt * acceleration;
		result.position += dt * result.velocity;
#ifdef is_variable_timestep
		result.cfl_time = (std::min)({gravity_time, crossing_time, pressure_time, signal_time});
#endif
		return result;
	}

	void iterate_subtree(node* root, bool track_visits)
	{
		const auto& grid = spatial_neighbors;
		uint32_t i = root->spatial_index;
		constexpr auto width = gravity_tree::batch_size;
		for (; i + width <= root->spatial_end; i += width)
		{
			point gravity[width];
			grid.gravity.force_batch(grid.particle_nodes.data() + i, gravity);
			for (int lane = 0; lane < width; ++lane)
				next_particles[i + lane] = iterate_over_particle(i + lane, gravity[lane], local_time_step);
			// This is only a display hint. The renderer never reads next_particles.
			if (track_visits)
				root->visited_end.store(i + width, std::memory_order_relaxed);
		}
		for (; i < root->spatial_end; ++i)
		{
			const point gravity = grid.gravity.force(grid.particle_nodes[i]->mass_center);
			next_particles[i] = iterate_over_particle(i, gravity, local_time_step);
		}
		if (track_visits)
			root->visited_end.store(i, std::memory_order_relaxed);
	}

	void compute_updates(bool parallel)
	{
		next_particles.resize(spatial_neighbors.particle_nodes.size());
		if (next_particles.empty())
			return;
		const bool track_visits = flickering.load(std::memory_order_relaxed);
		if (parallel && next_particles.size() >= 512)
			std::for_each(std::execution::par, _subdivision_roots.begin(), _subdivision_roots.end(),
				[this, track_visits](node* subtree) { iterate_subtree(subtree, track_visits); });
		else
			iterate_subtree(current.root_node, track_visits);
	}

	void integrate(bool parallel)
	{
		compute_updates(parallel);
		rebuild_tree();
	}

	void rebuild_tree()
	{
		// Workers write only their own leaf ranges. Build the next tree once
		// in spatial order, independent of which thread finished first.
		const auto lower = buffer.root_node->leftbottom_corner;
		const auto upper = buffer.root_node->righttop_corner;
		size_t count = 0;
		for (auto& p : next_particles)
		{
			if (!std::isfinite(p.position[0]) || !std::isfinite(p.position[1]) ||
				!std::isfinite(p.velocity[0]) || !std::isfinite(p.velocity[1]) ||
				!std::isfinite(p.acceleration[0]) || !std::isfinite(p.acceleration[1]) ||
				!std::isfinite(p.mass) || !std::isfinite(p.radius) || !std::isfinite(p.energy)
#ifdef is_variable_timestep
				|| !std::isfinite(p.cfl_time)
#endif
				)
			{
				continue;
			}
			if (!grav_eq_utils::point_in_square(lower, upper, p.position))
				for (int axis = 0; axis < 2; ++axis)
				{
					const auto range = upper[axis] - lower[axis];
					auto wrapped = std::fmod(p.position[axis] - lower[axis], range);
					if (wrapped < 0)
						wrapped += range;
					p.position[axis] = lower[axis] + wrapped;
				}
			if (&p != &next_particles[count])
				next_particles[count] = p;
			++count;
		}
		if (count != next_particles.size())
		{
			rejected_particles += next_particles.size() - count;
			printf("%zu non-finite particle states rejected\n", next_particles.size() - count);
			next_particles.resize(count);
		}
		buffer.rebuild(next_particles);
	}

	static size_t subtree_particle_count(const node* root)
	{
		if (!root || root->spatial_index == sph_field::invalid_index)
			return 0;
		return root->spatial_end - root->spatial_index;
	}

	inline void build_subdivision_tasks()
	{
		const size_t total_particles = subtree_particle_count(current.root_node);
		_subdivision_roots.clear();
		if (!total_particles)
			return;

		constexpr size_t tasks_per_worker = 8;
		const size_t target_task_count = (std::min)(
			total_particles,
			num_of_threads * tasks_per_worker);
		using weighted_root = std::pair<size_t, node*>;
		std::priority_queue<weighted_root> frontier;
		frontier.push({total_particles, current.root_node});

		while (frontier.size() < target_task_count)
		{
			const auto [particle_count, subtree_root] = frontier.top();
			frontier.pop();

			if (!subtree_root->particles_count_in_subtrees)
			{
				frontier.push({particle_count, subtree_root});
				break;
			}

			size_t child_count = 0;
			for (int position = node::positioning::leftbottom;
				position < node::positioning::null;
				position++)
			{
				node* child = subtree_root->get(
					static_cast<node::positioning>(position));
				const size_t child_particles = subtree_particle_count(child);
				if (child_particles)
				{
					frontier.push({child_particles, child});
					child_count++;
				}
			}

			if (!child_count)
			{
				frontier.push({particle_count, subtree_root});
				break;
			}
		}

		_subdivision_roots.reserve(frontier.size());
		while (!frontier.empty())
		{
			_subdivision_roots.push_back(frontier.top().second);
			frontier.pop();
		}
	}

	void prepare_iteration()
	{
		spatial_neighbors.build_neighbor_graph(current.root_node, heat_capacity, polytropic_coef);
		build_subdivision_tasks();
	}

	void choose_time_step(current_float_t minimum = 1e-10f)
	{
#ifdef is_variable_timestep
		local_time_step = (std::max)((std::min)(
			current.root_node->mass_center.cfl_time, time_step.load()), minimum);
#else
		local_time_step = time_step.load();
#endif
	}

	void finish_iteration()
	{
		current.swap(buffer);
		total_time += local_time_step;
	}

	void toggle_pause()
	{
		std::lock_guard guard(pause_mutex);
		is_paused = !is_paused;
		resumed.notify_all();
	}

	void start_threads()
	{
		if (simulation_thread.joinable())
			return;
		prepare_iteration();
		rendered_field = spatial_neighbors;
		simulation_thread = std::jthread([this](std::stop_token stop)
		{
			auto last_measure = std::chrono::steady_clock::now();
			while (!stop.stop_requested())
			{
				{
					std::unique_lock lock(pause_mutex);
					if (!resumed.wait(lock, stop, [this] { return !is_paused; }))
						break;
				}
				choose_time_step();
				integrate(true);

				// The renderer can keep reading the current tree and sampled
				// fields while workers prepare the entire next frame.
				spatial_neighbors.build_neighbor_graph(buffer.root_node, heat_capacity, polytropic_coef);
				{
					std::lock_guard guard(pre_swap);
					current.swap(buffer);
					rendered_field = spatial_neighbors;
				}
				total_time += local_time_step;
				build_subdivision_tasks();

				const auto now = std::chrono::steady_clock::now();
				if (now - last_measure >= std::chrono::seconds(3))
				{
					printf("%zu particles\ntime_step: %.10f; total_time: %f\n",
						spatial_neighbors.particle_nodes.size(), local_time_step, total_time);
					last_measure = now;
				}
			}
		});
	}
};
