#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <algorithm>
#include <fstream>
#include <limits>
#include <memory>
#include <new>
#include <random>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

#include "doctest.h"

#ifdef SINGLE_HEADER
#include "cista.h"
#else
#include "cista/containers/rtree.h"
#include "cista/serialization.h"
#include "cista/targets/file.h"
#endif

namespace cista {
template <typename T, std::uint32_t Dims = 2U>
using rtree = cista::raw::rtree<T, Dims>;
}

// For a buffer that is aligned for types with a larger alignment than the one
// that the heap guarantees (8 bytes on 32bit Windows).
template <typename T, std::size_t Alignment>
struct aligned_allocator {
  using value_type = T;

  template <typename U>
  struct rebind {
    using other = aligned_allocator<U, Alignment>;
  };

  aligned_allocator() = default;
  template <typename U>
  aligned_allocator(aligned_allocator<U, Alignment> const&) noexcept {}

  T* allocate(std::size_t const n) {
    return static_cast<T*>(
        ::operator new(n * sizeof(T), std::align_val_t{Alignment}));
  }
  void deallocate(T* const p, std::size_t) noexcept {
    ::operator delete(p, std::align_val_t{Alignment});
  }

  friend bool operator==(aligned_allocator const&, aligned_allocator const&) {
    return true;
  }
  friend bool operator!=(aligned_allocator const&, aligned_allocator const&) {
    return false;
  }
};

template <cista::mode Mode, std::size_t Alignment, typename T>
auto serialize_aligned(T& x) {
  using buf_t =
      std::vector<std::uint8_t, aligned_allocator<std::uint8_t, Alignment>>;
  auto b = cista::buf<buf_t>{};
  cista::serialize<Mode>(b, x);
  return std::move(b.buf_);
}

// HELPER FUNCTIONS
void fill_rand_rect(std::vector<cista::rtree<size_t>::rect>& rand_vector) {
  float min_x = (float(rand()) / float((RAND_MAX)) * 360) - 180;
  float min_y = (float(rand()) / float((RAND_MAX)) * 180) - 90;
  cista::rtree<size_t>::rect rand_rect = {
      {min_x, min_y},
      {min_x + (float(rand()) / float((RAND_MAX)) * 2),
       min_y + (float(rand()) / float((RAND_MAX)) * 2)}};
  rand_vector.emplace_back(rand_rect);
}

// Counts how often a part of the buffer is written again.
struct counting_target : public cista::buf<cista::byte_buf> {
  using base = cista::buf<cista::byte_buf>;

  template <typename T>
  void write(std::size_t const pos, T const& val) {
    ++n_writes_;
    base::write(pos, val);
  }
  cista::offset_t write(void const* ptr, std::size_t const size,
                        std::size_t const alignment = 0U) {
    return base::write(ptr, size, alignment);
  }

  std::size_t n_writes_{0U};
};

// 200 entries, up to 64 per node: there are leaves (with data) and at least one
// branch (with children). The nodes are the last part of the buffer. All of
// their integers have to be converted: count, children, data and integer
// coordinates. Like everywhere else, floating point numbers are not converted.
template <typename NumType>
void check_rtree_big_endian() {
  using rtree = cista::offset::rtree<std::uint32_t, 2U, NumType>;
  constexpr auto const kMode =
      cista::mode::SERIALIZE_BIG_ENDIAN | cista::mode::DEEP_CHECK;

  auto t = rtree{};
  for (auto i = 0U; i != 200U; ++i) {
    auto const x = static_cast<NumType>(i);
    t.insert({x, x}, {x, x}, i);
  }
  auto buf = cista::serialize<kMode>(t);

  auto const n_nodes = t.nodes_.size();
  auto const* nodes = reinterpret_cast<typename rtree::node const*>(
      buf.data() + buf.size() - n_nodes * sizeof(typename rtree::node));
  auto n_branches = 0U;
  for (auto i = 0U; i != n_nodes; ++i) {
    auto const& expected = t.nodes_[typename rtree::node_idx_t{i}];
    CHECK(cista::convert_endian<kMode>(nodes[i].count_) == expected.count_);
    CHECK(nodes[i].kind_ == expected.kind_);
    auto const is_leaf = expected.kind_ == rtree::kind::kLeaf;
    n_branches += is_leaf ? 0U : 1U;
    for (auto j = 0U; j != expected.count_; ++j) {
      if (is_leaf) {
        CHECK(cista::convert_endian<kMode>(nodes[i].data_[j]) ==
              expected.data_[j]);
      } else {
        CHECK(cista::convert_endian<kMode>(nodes[i].children_[j].v_) ==
              expected.children_[j].v_);
      }
      if constexpr (std::is_integral_v<NumType>) {
        CHECK(cista::convert_endian<kMode>(nodes[i].rects_[j].min_[0]) ==
              expected.rects_[j].min_[0]);
      }
    }
  }
  CHECK(n_branches != 0U);

  // Each entry is still found at its position, and nothing else.
  auto const* loaded = cista::deserialize<rtree, kMode>(buf);
  for (auto i = 0U; i != 200U; ++i) {
    auto const x = static_cast<NumType>(i);
    auto found = std::vector<std::uint32_t>{};
    loaded->search({x, x}, {x, x},
                   [&](auto const&, auto const&, std::uint32_t const data) {
                     found.emplace_back(data);
                     return true;
                   });
    CHECK(found == std::vector<std::uint32_t>{i});
  }
}

TEST_SUITE("rtree") {
  TEST_CASE("big endian") {
    SUBCASE("float coordinates") { check_rtree_big_endian<float>(); }
    SUBCASE("integer coordinates") { check_rtree_big_endian<std::int32_t>(); }
  }

  TEST_CASE("sort by axis") {
    int N = 10;

    std::vector<cista::rtree<size_t>::rect> rand_rects_list;
    for (int i = 0; i < N; ++i) {
      fill_rand_rect(rand_rects_list);
    }

    cista::rtree<size_t> rt;
    for (size_t i = 0; i < rand_rects_list.size(); ++i) {
      cista::rtree<size_t>::coord_t min = rand_rects_list[i].min_;
      cista::rtree<size_t>::coord_t max = rand_rects_list[i].max_;
      rt.insert(min, max, i);
    }

    rt.get_node(rt.m_.root_).sort_by_axis(0, true, true);
    bool sorted = true;
    for (size_t i = 0; i < rt.get_node(rt.m_.root_).count_ - 1; ++i) {
      if (rt.get_node(rt.m_.root_).rects_[i].max_[0] <
          rt.get_node(rt.m_.root_).rects_[i + 1].max_[0]) {
        sorted = false;
      }
    }
    CHECK(sorted);
  }

  TEST_CASE("new node") {
    int N = 10;
    std::vector<cista::rtree<size_t>::rect> rand_rects_list;
    for (int i = 0; i < N; ++i) {
      fill_rand_rect(rand_rects_list);
    }

    cista::rtree<size_t> rt;
    for (size_t i = 0; i < rand_rects_list.size(); ++i) {
      cista::rtree<size_t>::coord_t min = rand_rects_list[i].min_;
      cista::rtree<size_t>::coord_t max = rand_rects_list[i].max_;
      rt.insert(min, max, i);
    }

    CHECK((rt.nodes_.size() == 1U));
    rt.node_new(cista::rtree<size_t>::kind::kLeaf);
    CHECK((rt.nodes_.size() == 2U));
  }

  TEST_CASE("move from node to node") {
    int N = 10;
    std::vector<cista::rtree<size_t>::rect> rand_rects_list;
    for (int i = 0; i < N; ++i) {
      fill_rand_rect(rand_rects_list);
    }

    cista::rtree<size_t> rt;
    for (size_t i = 0; i < rand_rects_list.size(); ++i) {
      cista::rtree<size_t>::coord_t min = rand_rects_list[i].min_;
      cista::rtree<size_t>::coord_t max = rand_rects_list[i].max_;
      rt.insert(min, max, i);
    }

    cista::rtree<size_t>::node_idx_t other_node;
    other_node = rt.node_new(cista::rtree<size_t>::kind::kLeaf);
    rt.get_node(rt.m_.root_)
        .move_rect_at_index_into(5, rt.get_node(other_node));
    rt.get_node(rt.m_.root_)
        .move_rect_at_index_into(5, rt.get_node(other_node));
    rt.get_node(rt.m_.root_)
        .move_rect_at_index_into(5, rt.get_node(other_node));
    CHECK((rt.get_node(other_node).count_ == 3));
    CHECK((rt.get_node(rt.m_.root_).count_ == 7));
  }

#ifndef CISTA_TEST_NO_RAW_SERIALIZATION
  TEST_CASE("random insert") {
    int N = 100000;
    std::vector<cista::rtree<size_t>::rect> rand_rects_list;
    srand(static_cast<unsigned>(time(nullptr)));

    auto buf = cista::byte_buf{};

    {
      for (int i = 0; i < N; ++i) {
        fill_rand_rect(rand_rects_list);
      }

      cista::rtree<size_t> rt;
      for (size_t i = 0; i < rand_rects_list.size(); ++i) {
        cista::rtree<size_t>::coord_t min = rand_rects_list[i].min_;
        cista::rtree<size_t>::coord_t max = rand_rects_list[i].max_;
        rt.insert(min, max, i);
      }

      buf = cista::serialize(rt);
    }

    auto const& rt = *cista::deserialize<cista::rtree<size_t>>(buf);
    for (size_t i = 0; i < rand_rects_list.size(); ++i) {
      cista::rtree<size_t>::coord_t min = rand_rects_list[i].min_;
      cista::rtree<size_t>::coord_t max = rand_rects_list[i].max_;
      bool found_correct = false;

      rt.search(
          min, max,
          [min, max, i, &found_correct, &rt](
              cista::rtree<size_t>::coord_t const& min_temp,
              cista::rtree<size_t>::coord_t const& max_temp, size_t data) {
            if (rt.m_.rect_.coord_t_equal(min, min_temp) &&
                rt.m_.rect_.coord_t_equal(max, max_temp) && data == i) {
              found_correct = true;
            }
            return true;
          });

      CHECK(found_correct);
    }
  }
#endif

  TEST_CASE("simple delete: depth 1") {
    int N = 10;
    std::vector<cista::rtree<size_t>::rect> rand_rects_list;
    srand(static_cast<unsigned>(time(nullptr)));

    for (int i = 0; i < N; ++i) {
      fill_rand_rect(rand_rects_list);
    }

    cista::rtree<size_t> rt;
    for (size_t i = 0; i < rand_rects_list.size(); ++i) {
      cista::rtree<size_t>::coord_t min = rand_rects_list[i].min_;
      cista::rtree<size_t>::coord_t max = rand_rects_list[i].max_;
      rt.insert(min, max, i);
    }

    size_t index = 5;
    cista::rtree<size_t>::coord_t min = rand_rects_list[index].min_;
    cista::rtree<size_t>::coord_t max = rand_rects_list[index].max_;
    bool found_correct = false;

    rt.search(min, max,
              [min, max, index, &found_correct, &rt](
                  cista::rtree<size_t>::coord_t const& min_temp,
                  cista::rtree<size_t>::coord_t const& max_temp, size_t data) {
                if (rt.m_.rect_.coord_t_equal(min, min_temp) &&
                    rt.m_.rect_.coord_t_equal(max, max_temp) && data == index) {
                  found_correct = true;
                }
                return true;
              });

    CHECK((found_correct));

    rt.delete_element(min, max, index);

    found_correct = false;
    rt.search(min, max,
              [min, max, index, &found_correct, &rt](
                  cista::rtree<size_t>::coord_t const& min_temp,
                  cista::rtree<size_t>::coord_t const& max_temp, size_t data) {
                if (rt.m_.rect_.coord_t_equal(min, min_temp) &&
                    rt.m_.rect_.coord_t_equal(max, max_temp) && data == index) {
                  found_correct = true;
                }
                return true;
              });

    CHECK((!found_correct));
  }

  TEST_CASE("simple delete: depth 2") {
    int N = 70;
    std::vector<cista::rtree<size_t>::rect> rand_rects_list;
    srand(static_cast<unsigned>(time(nullptr)));

    if (true) {
      for (int i = 0; i < N; ++i) {
        fill_rand_rect(rand_rects_list);
      }
    }

    cista::rtree<size_t> rt;
    for (size_t i = 0; i < rand_rects_list.size(); ++i) {
      cista::rtree<size_t>::coord_t min = rand_rects_list[i].min_;
      cista::rtree<size_t>::coord_t max = rand_rects_list[i].max_;
      rt.insert(min, max, i);
    }

    cista::rtree<size_t>::node_idx_t temp_id;
    temp_id.v_ = 2;
    size_t index = rt.get_node(temp_id).data_[1];
    cista::rtree<size_t>::coord_t min = rand_rects_list[index].min_;
    cista::rtree<size_t>::coord_t max = rand_rects_list[index].max_;
    bool found_correct = false;

    rt.search(min, max,
              [min, max, index, &found_correct, &rt](
                  cista::rtree<size_t>::coord_t const& min_temp,
                  cista::rtree<size_t>::coord_t const& max_temp, size_t data) {
                if (rt.m_.rect_.coord_t_equal(min, min_temp) &&
                    rt.m_.rect_.coord_t_equal(max, max_temp) && data == index) {
                  found_correct = true;
                }
                return true;
              });

    CHECK((found_correct));

    rt.delete_element(min, max, index);

    found_correct = false;
    rt.search(min, max,
              [min, max, index, &found_correct, &rt](
                  cista::rtree<size_t>::coord_t const& min_temp,
                  cista::rtree<size_t>::coord_t const& max_temp, size_t data) {
                if (rt.m_.rect_.coord_t_equal(min, min_temp) &&
                    rt.m_.rect_.coord_t_equal(max, max_temp) && data == index) {
                  found_correct = true;
                }
                return true;
              });

    CHECK((!found_correct));
  }

  TEST_CASE("delete node") {
    int N = 70;
    std::vector<cista::rtree<size_t>::rect> rand_rects_list;
    srand(static_cast<unsigned>(time(nullptr)));

    for (int i = 0; i < N; ++i) {
      fill_rand_rect(rand_rects_list);
    }

    cista::rtree<size_t> rt;
    for (size_t i = 0; i < rand_rects_list.size(); ++i) {
      cista::rtree<size_t>::coord_t min = rand_rects_list[i].min_;
      cista::rtree<size_t>::coord_t max = rand_rects_list[i].max_;
      rt.insert(min, max, i);
    }

    for (int i = static_cast<int>(
             rt.get_node(rt.get_node(rt.m_.root_).children_[0]).count_ - 1);
         i >= 0; --i) {
      auto& temp_rect = rt.get_node(rt.get_node(rt.m_.root_).children_[0])
                            .rects_[static_cast<size_t>(i)];
      auto& temp_data = rt.get_node(rt.get_node(rt.m_.root_).children_[0])
                            .data_[static_cast<size_t>(i)];

      bool found_correct = false;

      rt.search(
          temp_rect.min_, temp_rect.max_,
          [temp_rect, temp_data, &found_correct, &rt](
              cista::rtree<size_t>::coord_t const& min_temp,
              cista::rtree<size_t>::coord_t const& max_temp, size_t data) {
            if (rt.m_.rect_.coord_t_equal(temp_rect.min_, min_temp) &&
                rt.m_.rect_.coord_t_equal(temp_rect.max_, max_temp) &&
                data == temp_data) {
              found_correct = true;
            }
            return true;
          });

      CHECK((found_correct));

      rt.delete_element(temp_rect.min_, temp_rect.max_, temp_data);

      found_correct = false;

      rt.search(
          temp_rect.min_, temp_rect.max_,
          [temp_rect, temp_data, &found_correct, &rt](
              cista::rtree<size_t>::coord_t const& min_temp,
              cista::rtree<size_t>::coord_t const& max_temp, size_t data) {
            if (rt.m_.rect_.coord_t_equal(temp_rect.min_, min_temp) &&
                rt.m_.rect_.coord_t_equal(temp_rect.max_, max_temp) &&
                data == temp_data) {
              found_correct = true;
            }
            return true;
          });

      CHECK((!found_correct));
    }
  }

  TEST_CASE("delete root") {
    int N = 70;
    std::vector<cista::rtree<size_t>::rect> rand_rects_list;
    srand(static_cast<unsigned>(time(nullptr)));

    if (true) {
      for (int i = 0; i < N; ++i) {
        fill_rand_rect(rand_rects_list);
      }
    }

    cista::rtree<size_t> rt;
    for (size_t i = 0; i < rand_rects_list.size(); ++i) {
      cista::rtree<size_t>::coord_t min = rand_rects_list[i].min_;
      cista::rtree<size_t>::coord_t max = rand_rects_list[i].max_;
      rt.insert(min, max, i);
    }

    for (size_t i = 0; i < rand_rects_list.size(); ++i) {
      cista::rtree<size_t>::coord_t min = rand_rects_list[i].min_;
      cista::rtree<size_t>::coord_t max = rand_rects_list[i].max_;
      bool found_correct = false;

      rt.search(
          min, max,
          [min, max, i, &found_correct, &rt](
              cista::rtree<size_t>::coord_t const& min_temp,
              cista::rtree<size_t>::coord_t const& max_temp, size_t data) {
            if (rt.m_.rect_.coord_t_equal(min, min_temp) &&
                rt.m_.rect_.coord_t_equal(max, max_temp) && data == i) {
              found_correct = true;
            }
            return true;
          });

      CHECK((found_correct));

      rt.delete_element(rand_rects_list[i].min_, rand_rects_list[i].max_, i);

      found_correct = false;

      rt.search(
          min, max,
          [min, max, i, &found_correct, &rt](
              cista::rtree<size_t>::coord_t const& min_temp,
              cista::rtree<size_t>::coord_t const& max_temp, size_t data) {
            if (rt.m_.rect_.coord_t_equal(min, min_temp) &&
                rt.m_.rect_.coord_t_equal(max, max_temp) && data == i) {
              found_correct = true;
            }
            return true;
          });

      CHECK((!found_correct));
    }
  }

  TEST_CASE("insert after delete") {
    int N = 10000;
    std::vector<cista::rtree<size_t>::rect> rand_rects_list;
    srand(static_cast<unsigned>(time(nullptr)));

    for (int i = 0; i < N; ++i) {
      fill_rand_rect(rand_rects_list);
    }

    cista::rtree<size_t> rt;
    for (size_t i = 0; i < rand_rects_list.size(); ++i) {
      cista::rtree<size_t>::coord_t min = rand_rects_list[i].min_;
      cista::rtree<size_t>::coord_t max = rand_rects_list[i].max_;
      rt.insert(min, max, i);
    }

    cista::rtree<size_t>::node_idx_t temp_id;
    temp_id.v_ = 2;
    for (size_t i = 0; i < rand_rects_list.size(); ++i) {
      cista::rtree<size_t>::coord_t min = rand_rects_list[i].min_;
      cista::rtree<size_t>::coord_t max = rand_rects_list[i].max_;
      bool found_correct = false;

      rt.search(
          min, max,
          [min, max, i, &found_correct, &rt](
              cista::rtree<size_t>::coord_t const& min_temp,
              cista::rtree<size_t>::coord_t const& max_temp, size_t data) {
            if (rt.m_.rect_.coord_t_equal(min, min_temp) &&
                rt.m_.rect_.coord_t_equal(max, max_temp) && data == i) {
              found_correct = true;
            }
            return true;
          });

      CHECK((found_correct));

      rt.delete_element(rand_rects_list[i].min_, rand_rects_list[i].max_, i);

      found_correct = false;

      rt.search(
          min, max,
          [min, max, i, &found_correct, &rt](
              cista::rtree<size_t>::coord_t const& min_temp,
              cista::rtree<size_t>::coord_t const& max_temp, size_t data) {
            if (rt.m_.rect_.coord_t_equal(min, min_temp) &&
                rt.m_.rect_.coord_t_equal(max, max_temp) && data == i) {
              found_correct = true;
            }
            return true;
          });

      CHECK((!found_correct));
    }

    uint32_t tree_size_after_deletion = rt.nodes_.size();

    for (size_t i = 0; i < rand_rects_list.size(); ++i) {
      cista::rtree<size_t>::coord_t min = rand_rects_list[i].min_;
      cista::rtree<size_t>::coord_t max = rand_rects_list[i].max_;
      rt.insert(min, max, i);

      bool found_correct = false;

      rt.search(
          min, max,
          [min, max, i, &found_correct, &rt](
              cista::rtree<size_t>::coord_t const& min_temp,
              cista::rtree<size_t>::coord_t const& max_temp, size_t data) {
            if (rt.m_.rect_.coord_t_equal(min, min_temp) &&
                rt.m_.rect_.coord_t_equal(max, max_temp) && data == i) {
              found_correct = true;
            }
            return true;
          });

      CHECK((found_correct));
    }

    CHECK((tree_size_after_deletion == rt.nodes_.size()));
  }

  TEST_CASE("custom data struct") {
    uint32_t N = 1000;
    srand(static_cast<unsigned>(time(nullptr)));

    struct custom_data_type {
      bool operator==(custom_data_type const& other_struct) const {
        auto result = (other_struct.integer_data == integer_data);
        for (auto i = 0U; i != array_data.size(); ++i) {
          result = result && (array_data[i] == other_struct.array_data[i]);
        }
        return result;
      }

      uint32_t integer_data;
      std::array<uint32_t, 10> array_data;
      uint32_t* int_array_data;
    };

    std::vector<cista::rtree<size_t>::rect> rand_rects_list;
    std::vector<custom_data_type> data_input_list;
    if (true) {
      for (uint32_t i = 0; i < N; ++i) {
        fill_rand_rect(rand_rects_list);

        custom_data_type input_data{};
        input_data.integer_data = i;
        // input_data.string_data = std::to_string(i);
        input_data.int_array_data =
            static_cast<uint32_t*>(malloc(sizeof(uint32_t) * i));
        for (uint32_t j = 0; j < input_data.array_data.size(); ++j) {
          input_data.array_data[j] = i + j;
        }
        data_input_list.emplace_back(input_data);
      }
    }

    cista::rtree<custom_data_type> rt;
    for (size_t i = 0; i < rand_rects_list.size(); ++i) {
      cista::rtree<custom_data_type>::coord_t min = rand_rects_list[i].min_;
      cista::rtree<custom_data_type>::coord_t max = rand_rects_list[i].max_;
      rt.insert(min, max, data_input_list[i]);
    }

    for (size_t i = 0; i < rand_rects_list.size(); ++i) {
      cista::rtree<custom_data_type>::coord_t min = rand_rects_list[i].min_;
      cista::rtree<custom_data_type>::coord_t max = rand_rects_list[i].max_;
      bool found_correct = false;

      rt.search(min, max,
                [min, max, i, &data_input_list, &found_correct, &rt](
                    cista::rtree<custom_data_type>::coord_t const& min_temp,
                    cista::rtree<custom_data_type>::coord_t const& max_temp,
                    custom_data_type data) {
                  if (rt.m_.rect_.coord_t_equal(min, min_temp) &&
                      rt.m_.rect_.coord_t_equal(max, max_temp) &&
                      data == data_input_list[i]) {
                    found_correct = true;
                  }
                  return true;
                });

      CHECK((found_correct));
      cista::rtree<custom_data_type>::coord_t const temp_const_min =
          rand_rects_list[i].min_;
      cista::rtree<custom_data_type>::coord_t const temp_const_max =
          rand_rects_list[i].max_;

      rt.delete_element(temp_const_min, temp_const_max, data_input_list[i]);

      found_correct = false;

      rt.search(min, max,
                [min, max, i, &data_input_list, &found_correct, &rt](
                    cista::rtree<custom_data_type>::coord_t const& min_temp,
                    cista::rtree<custom_data_type>::coord_t const& max_temp,
                    custom_data_type data) {
                  if (rt.m_.rect_.coord_t_equal(min, min_temp) &&
                      rt.m_.rect_.coord_t_equal(max, max_temp) &&
                      data == data_input_list[i]) {
                    found_correct = true;
                  }
                  return true;
                });

      CHECK((!found_correct));
    }

    uint32_t tree_size_after_deletion = rt.nodes_.size();

    for (size_t i = 0; i < rand_rects_list.size(); ++i) {
      cista::rtree<custom_data_type>::coord_t min = rand_rects_list[i].min_;
      cista::rtree<custom_data_type>::coord_t max = rand_rects_list[i].max_;
      rt.insert(min, max, data_input_list[i]);

      bool found_correct = false;

      rt.search(min, max,
                [min, max, i, &data_input_list, &found_correct, &rt](
                    cista::rtree<custom_data_type>::coord_t const& min_temp,
                    cista::rtree<custom_data_type>::coord_t const& max_temp,
                    custom_data_type data) {
                  if (rt.m_.rect_.coord_t_equal(min, min_temp) &&
                      rt.m_.rect_.coord_t_equal(max, max_temp) &&
                      data == data_input_list[i]) {
                    found_correct = true;
                  }
                  return true;
                });

      CHECK((found_correct));
    }

    for (auto& i : data_input_list) {
      free(i.int_array_data);
    }

    CHECK((tree_size_after_deletion == rt.nodes_.size()));
  }

  TEST_CASE("multiple dims rectangle") {
    int N = 1000;
    srand(static_cast<unsigned>(time(nullptr)));

    // 1D
    const uint32_t dims_1D = 1;
    using rt_1D_t = cista::rtree<size_t, dims_1D>;
    std::vector<rt_1D_t::rect> rand_rects_list_1D;

    for (int i = 0; i < N; ++i) {
      rt_1D_t::rect rand_rect{};
      for (uint32_t j = 0; j < dims_1D; j++) {
        rand_rect.min_[j] = (float(rand()) / float((RAND_MAX)) * 100) - 50;
        rand_rect.max_[j] =
            rand_rect.min_[j] + (float(rand()) / float((RAND_MAX)) * 2);
      }
      rand_rects_list_1D.emplace_back(rand_rect);
    }

    rt_1D_t rt_1D;
    for (size_t i = 0; i < rand_rects_list_1D.size(); ++i) {
      rt_1D_t::coord_t const min = rand_rects_list_1D[i].min_;
      rt_1D_t::coord_t const max = rand_rects_list_1D[i].max_;
      rt_1D.insert(min, max, i);
    }

    for (size_t i = 0; i < rand_rects_list_1D.size(); ++i) {
      rt_1D_t::coord_t const min = rand_rects_list_1D[i].min_;
      rt_1D_t::coord_t const max = rand_rects_list_1D[i].max_;
      bool found_correct = false;

      rt_1D.search(min, max,
                   [=, &found_correct, &rt_1D](rt_1D_t::coord_t const& min_temp,
                                               rt_1D_t::coord_t const& max_temp,
                                               size_t data) {
                     if (rt_1D.m_.rect_.coord_t_equal(min, min_temp) &&
                         rt_1D.m_.rect_.coord_t_equal(max, max_temp) &&
                         data == i) {
                       found_correct = true;
                     }
                     return true;
                   });

      CHECK(found_correct);

      rt_1D.delete_element(rand_rects_list_1D[i].min_,
                           rand_rects_list_1D[i].max_, i);

      found_correct = false;

      rt_1D.search(min, max,
                   [=, &found_correct, &rt_1D](rt_1D_t::coord_t const& min_temp,
                                               rt_1D_t::coord_t const& max_temp,
                                               size_t data) {
                     if (rt_1D.m_.rect_.coord_t_equal(min, min_temp) &&
                         rt_1D.m_.rect_.coord_t_equal(max, max_temp) &&
                         data == i) {
                       found_correct = true;
                     }
                     return true;
                   });

      CHECK((!found_correct));
    }

    // 3D
    const uint32_t dims_3D = 3;
    using rt_3D_t = cista::rtree<size_t, dims_3D>;
    std::vector<rt_3D_t::rect> rand_rects_list_3D;

    for (int i = 0; i < N; ++i) {
      rt_3D_t::rect rand_rect{};
      for (uint32_t j = 0; j < dims_3D; j++) {
        rand_rect.min_[j] = (float(rand()) / float((RAND_MAX)) * 100) - 50;
        rand_rect.max_[j] =
            rand_rect.min_[j] + (float(rand()) / float((RAND_MAX)) * 2);
      }
      rand_rects_list_3D.emplace_back(rand_rect);
    }

    rt_3D_t rt_3D;
    for (size_t i = 0; i < rand_rects_list_1D.size(); ++i) {
      rt_3D_t::coord_t const min = rand_rects_list_3D[i].min_;
      rt_3D_t::coord_t const max = rand_rects_list_3D[i].max_;
      rt_3D.insert(min, max, i);
    }

    for (size_t i = 0; i < rand_rects_list_1D.size(); ++i) {
      rt_3D_t::coord_t const min = rand_rects_list_3D[i].min_;
      rt_3D_t::coord_t const max = rand_rects_list_3D[i].max_;
      bool found_correct = false;

      rt_3D.search(min, max,
                   [=, &found_correct, &rt_3D](rt_3D_t::coord_t const& min_temp,
                                               rt_3D_t::coord_t const& max_temp,
                                               size_t data) {
                     if (rt_3D.m_.rect_.coord_t_equal(min, min_temp) &&
                         rt_3D.m_.rect_.coord_t_equal(max, max_temp) &&
                         data == i) {
                       found_correct = true;
                     }
                     return true;
                   });

      CHECK(found_correct);

      rt_3D.delete_element(rand_rects_list_3D[i].min_,
                           rand_rects_list_3D[i].max_, i);

      found_correct = false;

      rt_3D.search(min, max,
                   [=, &found_correct, &rt_3D](rt_3D_t::coord_t const& min_temp,
                                               rt_3D_t::coord_t const& max_temp,
                                               size_t data) {
                     if (rt_3D.m_.rect_.coord_t_equal(min, min_temp) &&
                         rt_3D.m_.rect_.coord_t_equal(max, max_temp) &&
                         data == i) {
                       found_correct = true;
                     }
                     return true;
                   });

      CHECK((!found_correct));
    }

    // 8D
    const uint32_t dims_8D = 8;
    using rt_8D_t = cista::rtree<size_t, dims_8D>;
    std::vector<rt_8D_t::rect> rand_rects_list_8D;

    for (int i = 0; i < N; ++i) {
      rt_8D_t::rect rand_rect{};
      for (uint32_t j = 0; j < dims_8D; j++) {
        rand_rect.min_[j] = (float(rand()) / float((RAND_MAX)) * 100) - 50;
        rand_rect.max_[j] =
            rand_rect.min_[j] + (float(rand()) / float((RAND_MAX)) * 2);
      }
      rand_rects_list_8D.emplace_back(rand_rect);
    }

    rt_8D_t rt_8D;
    for (size_t i = 0; i < rand_rects_list_1D.size(); ++i) {
      rt_8D_t::coord_t const min = rand_rects_list_8D[i].min_;
      rt_8D_t::coord_t const max = rand_rects_list_8D[i].max_;
      rt_8D.insert(min, max, i);
    }

    for (size_t i = 0; i < rand_rects_list_1D.size(); ++i) {
      rt_8D_t::coord_t const min = rand_rects_list_8D[i].min_;
      rt_8D_t::coord_t const max = rand_rects_list_8D[i].max_;
      bool found_correct = false;

      rt_8D.search(min, max,
                   [=, &found_correct, &rt_8D](rt_8D_t::coord_t const& min_temp,
                                               rt_8D_t::coord_t const& max_temp,
                                               size_t data) {
                     if (rt_8D.m_.rect_.coord_t_equal(min, min_temp) &&
                         rt_8D.m_.rect_.coord_t_equal(max, max_temp) &&
                         data == i) {
                       found_correct = true;
                     }
                     return true;
                   });

      CHECK(found_correct);

      rt_8D.delete_element(rand_rects_list_8D[i].min_,
                           rand_rects_list_8D[i].max_, i);

      found_correct = false;

      rt_8D.search(min, max,
                   [=, &found_correct, &rt_8D](rt_8D_t::coord_t const& min_temp,
                                               rt_8D_t::coord_t const& max_temp,
                                               size_t data) {
                     if (rt_8D.m_.rect_.coord_t_equal(min, min_temp) &&
                         rt_8D.m_.rect_.coord_t_equal(max, max_temp) &&
                         data == i) {
                       found_correct = true;
                     }
                     return true;
                   });

      CHECK((!found_correct));
    }
  }

  TEST_CASE("read/write file") {
    int N = 1000;
    std::vector<cista::rtree<size_t>::rect> rand_rects_list;
    srand(static_cast<unsigned>(time(nullptr)));

    for (int i = 0; i < N; ++i) {
      fill_rand_rect(rand_rects_list);
    }

    cista::rtree<size_t> rt;
    for (size_t i = 0; i < rand_rects_list.size(); ++i) {
      cista::rtree<size_t>::coord_t min = rand_rects_list[i].min_;
      cista::rtree<size_t>::coord_t max = rand_rects_list[i].max_;
      rt.insert(min, max, i);
    }

    for (size_t i = 0; i < rand_rects_list.size(); ++i) {
      cista::rtree<size_t>::coord_t min = rand_rects_list[i].min_;
      cista::rtree<size_t>::coord_t max = rand_rects_list[i].max_;
      bool found_correct = false;

      rt.search(
          min, max,
          [min, max, i, &found_correct, &rt](
              cista::rtree<size_t>::coord_t const& min_temp,
              cista::rtree<size_t>::coord_t const& max_temp, size_t data) {
            if (rt.m_.rect_.coord_t_equal(min, min_temp) &&
                rt.m_.rect_.coord_t_equal(max, max_temp) && data == i) {
              found_correct = true;
            }
            return true;
          });

      CHECK((found_correct));
    }
    rt.write_meta("header.bin");

    cista::rtree<size_t> rt_uut;
    rt_uut.read_meta("header.bin");

    std::remove("header.bin");

    CHECK((rt.m_.rect_.equals(rt_uut.m_.rect_)));
    CHECK((rt.m_.root_.v_ == rt_uut.m_.root_.v_));
    CHECK((rt.m_.free_list_.v_ == rt_uut.m_.free_list_.v_));
    CHECK((rt.m_.count_ == rt_uut.m_.count_));
    CHECK((rt.m_.height_ == rt_uut.m_.height_));
    CHECK((rt.m_.path_hint_ == rt_uut.m_.path_hint_));
  }

  // A node holds padding, and entries that are not in use: after the last one,
  // and in the rest of the storage that branches and leaves share.
  TEST_CASE("ZERO_PADDING writes nothing but the entries in use") {
    using tree_t = cista::offset::rtree<std::uint64_t, 2U, float, 8U>;
    using node_t = tree_t::node;
    constexpr auto const N = 200U;
    auto const corner = [](unsigned const i) {
      return tree_t::coord_t{static_cast<float>(i % 20U),
                             static_cast<float>(i / 20U)};
    };
    // Some nodes lose all their entries, others a few.
    auto const stays = [](unsigned const i) {
      return (i < 40U || i >= 160U) && i % 7U != 0U;
    };

    // The same tree every time, but with `fill` where it holds no data.
    auto const build = [&](unsigned char const fill) {
      auto t = std::make_unique<tree_t>();
      for (auto i = 0U; i != N; ++i) {
        t->insert(corner(i), corner(i), std::uint64_t{i});
      }
      for (auto i = 0U; i != N; ++i) {
        if (!stays(i)) {
          t->delete_element(corner(i), corner(i), std::uint64_t{i});
        }
      }

      auto in_use = std::vector<bool>(t->nodes_.size(), false);
      auto todo = std::vector<tree_t::node_idx_t>{t->m_.root_};
      while (!todo.empty()) {
        auto const idx = todo.back();
        todo.pop_back();
        in_use[cista::to_idx(idx)] = true;
        auto const& n = t->get_node(idx);
        if (n.kind_ == tree_t::kind::kBranch) {
          for (auto i = 0U; i != n.count_; ++i) {
            todo.push_back(n.children_[i]);
          }
        }
      }

      auto idx = std::size_t{0U};
      for (auto& n : t->nodes_) {
        auto* const bytes = reinterpret_cast<unsigned char*>(&n);
        auto const after_kind = offsetof(node_t, kind_) + sizeof(n.kind_);
        std::memset(bytes + after_kind, fill,
                    offsetof(node_t, rects_) - after_kind);
        if (in_use[idx]) {
          auto const rects =
              offsetof(node_t, rects_) + n.count_ * sizeof(tree_t::rect);
          std::memset(bytes + rects, fill, offsetof(node_t, children_) - rects);
          auto const entries = offsetof(node_t, children_) +
                               n.count_ * (n.kind_ == tree_t::kind::kLeaf
                                               ? sizeof(std::uint64_t)
                                               : sizeof(tree_t::node_idx_t));
          std::memset(bytes + entries, fill, sizeof(node_t) - entries);
        }
        ++idx;
      }
      return t;
    };

    auto const a = build(0xEEU);
    auto const b = build(0xDDU);
    REQUIRE(a->m_.free_list_ != tree_t::node_idx_t::invalid());
    CHECK(cista::serialize(*a) != cista::serialize(*b));

    constexpr auto const MODE = cista::mode::ZERO_PADDING;
    auto const buf = cista::serialize<MODE>(*a);
    CHECK(buf == cista::serialize<MODE>(*b));
    // No element, coordinate, count or index has such a byte.
    CHECK(std::count(buf.begin(), buf.end(), 0xEEU) == 0);

    auto const& l = *cista::deserialize<tree_t, MODE>(buf);
    for (auto i = 0U; i != N; ++i) {
      auto found = false;
      l.search(corner(i), corner(i),
               [&](tree_t::coord_t const&, tree_t::coord_t const&,
                   std::uint64_t const data) {
                 found = found || data == i;
                 return true;
               });
      CHECK(found == stays(i));
    }
  }

  // Nothing of the entries of a node that is not in use any more is left, also
  // without ZERO_PADDING: it could be used again as a node of the other kind.
  TEST_CASE("a node that is free holds no entries") {
    using tree_t = cista::offset::rtree<std::uint64_t, 2U, float, 8U>;
    using node_t = tree_t::node;
    auto t = tree_t{};
    for (auto i = 0U; i != 100U; ++i) {
      auto const c = tree_t::coord_t{static_cast<float>(i), 1.0F};
      t.insert(c, c, std::uint64_t{0xEEEEEEEEEEEEEEEEULL});
    }
    for (auto i = 0U; i != 100U; ++i) {
      auto const c = tree_t::coord_t{static_cast<float>(i), 1.0F};
      t.delete_element(c, c, std::uint64_t{0xEEEEEEEEEEEEEEEEULL});
    }
    REQUIRE(t.m_.root_ == tree_t::node_idx_t::invalid());
    REQUIRE(t.nodes_.size() > 1U);
    for (auto const& n : t.nodes_) {
      auto const* const bytes = reinterpret_cast<unsigned char const*>(&n);
      CHECK(std::all_of(bytes + offsetof(node_t, rects_),
                        bytes + sizeof(node_t),
                        [](unsigned char const x) { return x == 0U; }));
    }
    auto const buf = cista::serialize(t);
    CHECK(std::count(buf.begin(), buf.end(), 0xEEU) == 0);

    // The nodes are used again.
    auto const n_nodes = t.nodes_.size();
    for (auto i = 0U; i != 100U; ++i) {
      auto const c = tree_t::coord_t{static_cast<float>(i), 1.0F};
      t.insert(c, c, std::uint64_t{i});
    }
    CHECK(t.nodes_.size() == n_nodes);
    auto found = 0U;
    t.search(
        {0.0F, 0.0F}, {100.0F, 2.0F},
        [&](tree_t::coord_t const&, tree_t::coord_t const&, std::uint64_t) {
          ++found;
          return true;
        });
    CHECK(found == 100U);
  }

  // The same for the entries that are not in use in a node that is.
  TEST_CASE("deleted entries do not reach a buffer") {
    auto const check = [](auto const mode, auto const num) {
      constexpr auto const MODE = decltype(mode)::value;
      using num_t = std::decay_t<decltype(num)>;
      using tree_t = cista::offset::rtree<std::uint64_t, 2U, num_t, 4U>;
      using coord_t = typename tree_t::coord_t;
      // None of the bytes of a deleted entry occurs in an entry that stays.
      // The highest byte of an integer stays 0, so that the area of a rectangle
      // does not overflow. (Not const and initialized by a lambda: MSVC then
      // ignores the memset and uses 0 in optimized builds.)
      auto secret = num_t{};
      std::memset(&secret, 0x4E,
                  sizeof(secret) - (std::is_integral_v<num_t> ? 1U : 0U));
      auto const corner = [&](unsigned const i) {
        return i % 2U == 0U
                   ? coord_t{static_cast<num_t>(i), static_cast<num_t>(1)}
                   : coord_t{static_cast<num_t>(i), secret};
      };
      auto const data = [](unsigned const i) {
        return i % 2U == 0U ? std::uint64_t{i} : 0x4E4E4E4E4E4E4E4EULL;
      };
      auto t = tree_t{};
      for (auto i = 0U; i != 64U; ++i) {
        t.insert(corner(i), corner(i), data(i));
      }
      auto const secrets = [&] {
        // (Not MODE: a local constant of the generic lambda around this one.)
        auto const b = cista::serialize<decltype(mode)::value>(t);
        return std::count(b.begin(), b.end(), 0x4EU);
      };
      REQUIRE(secrets() != 0);
      for (auto i = 1U; i < 64U; i += 2U) {
        t.delete_element(corner(i), corner(i), data(i));
      }
      REQUIRE(t.m_.count_ == 32U);
      CHECK(secrets() == 0);

      auto buf = cista::serialize<MODE>(t);
      auto const& l = *cista::deserialize<tree_t, MODE>(buf);
      auto found = 0U;
      l.search(corner(0U), coord_t{static_cast<num_t>(64), secret},
               [&](coord_t const&, coord_t const&, std::uint64_t) {
                 ++found;
                 return true;
               });
      CHECK(found == 32U);
    };
    using cista::mode;
    check(std::integral_constant<mode, mode::NONE>{}, float{});
    check(std::integral_constant<mode, mode::NONE>{}, std::int32_t{});
    check(std::integral_constant<mode, mode::SERIALIZE_BIG_ENDIAN>{},
          std::int32_t{});
    check(std::integral_constant<mode, mode::ZERO_PADDING>{}, float{});
  }

  // The vector saves blocks of nodes, without a patch for every node. In a
  // file, every write is a seek, too.
  TEST_CASE("nodes are saved with few writes") {
    using tree_t = cista::offset::rtree<std::uint64_t>;
    auto const corner = [](unsigned const i) {
      return tree_t::coord_t{static_cast<float>(i % 100U),
                             static_cast<float>(i / 100U)};
    };
    auto t = tree_t{};
    for (auto i = 0U; i != 10'000U; ++i) {
      t.insert(corner(i), corner(i), std::uint64_t{i});
    }
    for (auto i = 0U; i < 10'000U; i += 3U) {
      t.delete_element(corner(i), corner(i), std::uint64_t{i});
    }
    REQUIRE(t.nodes_.size() > 100U);

    auto target = counting_target{};
    cista::serialize(target, t);
    CHECK(target.n_writes_ < 50U);
    CHECK(target.buf_ == cista::serialize(t));
  }

  // Every byte of a saved node: the entries in use, and zeros behind them.
  // The nodes are saved in blocks of 1 MiB.
  TEST_CASE("a tree of several blocks") {
    using tree_t = cista::offset::rtree<std::uint64_t>;
    auto const corner = [](std::uint64_t const i) {
      return tree_t::coord_t{static_cast<float>(i % 251U),
                             static_cast<float>(i / 251U)};
    };
    constexpr auto const n = std::uint64_t{60'000U};
    auto t = tree_t{};
    for (auto i = std::uint64_t{0U}; i != n; ++i) {
      t.insert(corner(i), corner(i), i);
    }
    for (auto i = std::uint64_t{0U}; i < n; i += 3U) {
      t.delete_element(corner(i), corner(i), i);
    }

    auto buf = cista::serialize(t);
    CHECK(buf.size() > 2U * (std::size_t{1U} << 20U));
    {
      auto f = cista::file{"rtree_blocks.bin", "w+"};
      cista::serialize(f, t);
      CHECK(f.size() == buf.size());
      auto const content = f.content();
      CHECK(std::equal(buf.begin(), buf.end(), content.begin()));
    }
    std::remove("rtree_blocks.bin");

    auto const* const l = cista::deserialize<tree_t>(buf);
    REQUIRE(l->nodes_.size() == t.nodes_.size());
    for (auto const& node : l->nodes_) {
      if (node.kind_ == tree_t::kind::kLeaf) {
        for (auto i = node.count_; i < node.data_.size(); ++i) {
          REQUIRE(node.data_[i] == 0U);
          REQUIRE(node.rects_[i].min_ == tree_t::coord_t{});
          REQUIRE(node.rects_[i].max_ == tree_t::coord_t{});
        }
      }
    }
    auto found = std::vector<std::uint64_t>{};
    l->search({0.0F, 0.0F}, {1000.0F, 1000.0F},
              [&](tree_t::coord_t const&, tree_t::coord_t const&,
                  std::uint64_t const x) {
                found.push_back(x);
                return true;
              });
    std::sort(found.begin(), found.end());
    REQUIRE(found.size() == n - n / 3U);
    for (auto i = std::size_t{0U}; i != found.size(); ++i) {
      REQUIRE(found[i] == i / 2U * 3U + 1U + i % 2U);
    }
  }

  TEST_CASE("a saved node holds the entries in use and nothing else") {
    auto const check = [](auto const mode, auto const num, auto const max_items,
                          auto const to_data) {
      constexpr auto const MODE = decltype(mode)::value;
      using num_t = std::decay_t<decltype(num)>;
      using data_t = decltype(to_data(0U));
      using tree_t =
          cista::offset::rtree<data_t, 2U, num_t, decltype(max_items)::value>;
      using coord_t = typename tree_t::coord_t;
      auto const corner = [](unsigned const i) {
        return coord_t{static_cast<num_t>(i % 20U + 1U),
                       static_cast<num_t>(i / 20U + 1U)};
      };
      auto t = tree_t{};
      for (auto i = 0U; i != 400U; ++i) {
        t.insert(corner(i), corner(i), to_data(i));
      }
      for (auto i = 0U; i != 400U; ++i) {
        if (i % 3U != 0U || (i > 100U && i < 200U)) {
          t.delete_element(corner(i), corner(i), to_data(i));
        }
      }
      REQUIRE(t.nodes_.size() > 1U);

      auto buf = cista::serialize<MODE>(t);
      {
        auto f = cista::file{"rtree_node.bin", "w+"};
        cista::serialize<MODE>(f, t);
      }
      auto const content = cista::file{"rtree_node.bin", "r"}.content();
      REQUIRE(content.size() == buf.size());
      CHECK(std::memcmp(content.data(), buf.data(), buf.size()) == 0);

      auto const zero = [](auto const& x) {
        auto const* const bytes = reinterpret_cast<unsigned char const*>(&x);
        return std::all_of(bytes, bytes + sizeof(x),
                           [](unsigned char const b) { return b == 0U; });
      };
      auto const& l = *cista::deserialize<tree_t, MODE>(buf);
      REQUIRE(l.nodes_.size() == t.nodes_.size());
      for (auto n = typename tree_t::node_idx_t{0U}; n < t.nodes_.size(); ++n) {
        auto const& from = t.nodes_[n];
        auto const& to = l.nodes_[n];
        REQUIRE(from.count_ == to.count_);
        REQUIRE(from.kind_ == to.kind_);
        auto const used =
            from.kind_ == tree_t::kind::kEndFreeList ? 0U : from.n_entries();
        auto const is_leaf = from.kind_ == tree_t::kind::kLeaf;
        for (auto i = 0U; i != decltype(max_items)::value; ++i) {
          if (i >= used) {
            CHECK(zero(to.rects_[i]));
            CHECK((is_leaf ? zero(to.data_[i]) : zero(to.children_[i])));
          } else {
            CHECK(from.rects_[i].min_ == to.rects_[i].min_);
            CHECK(from.rects_[i].max_ == to.rects_[i].max_);
            CHECK((is_leaf ? from.data_[i] == to.data_[i]
                           : from.children_[i] == to.children_[i]));
          }
        }
      }
    };
    auto const all_modes = [&](auto const num, auto const max_items,
                               auto const to_data) {
      using cista::mode;
      check(std::integral_constant<mode, mode::NONE>{}, num, max_items,
            to_data);
      check(std::integral_constant<mode, mode::ZERO_PADDING>{}, num, max_items,
            to_data);
      check(std::integral_constant<mode, mode::SERIALIZE_BIG_ENDIAN>{}, num,
            max_items, to_data);
    };
    using id = cista::strong<std::uint16_t, struct id_>;
    all_modes(float{}, std::integral_constant<std::uint32_t, 64U>{},
              [](unsigned const i) { return std::uint64_t{i}; });
    all_modes(std::int32_t{}, std::integral_constant<std::uint32_t, 7U>{},
              [](unsigned const i) { return static_cast<std::uint8_t>(i); });
    all_modes(double{}, std::integral_constant<std::uint32_t, 33U>{},
              [](unsigned const i) { return id{i}; });
    all_modes(std::int16_t{}, std::integral_constant<std::uint32_t, 5U>{},
              [](unsigned const i) { return i % 2U == 0U; });
  }

  // Loading checks the structure of a tree: whatever insert and delete leave
  // behind has to pass.
  TEST_CASE("every tree can be loaded") {
    using tree_t = cista::offset::rtree<std::uint32_t, 2U, float, 4U>;
    auto random = std::mt19937{42U};
    for (auto run = 0U; run != 20U; ++run) {
      auto t = tree_t{};
      auto in_tree = std::vector<std::pair<tree_t::coord_t, std::uint32_t>>{};
      for (auto step = 0U; step != 600U; ++step) {
        // Grows, shrinks (to nothing in the end), grows again.
        auto const grows = step < 200U || step >= 500U;
        if (in_tree.empty() || random() % 8U < (grows ? 7U : 1U)) {
          auto const c = tree_t::coord_t{static_cast<float>(random() % 50U),
                                         static_cast<float>(random() % 50U)};
          t.insert(c, c, step);
          in_tree.emplace_back(c, step);
        } else {
          auto const i = random() % in_tree.size();
          t.delete_element(in_tree[i].first, in_tree[i].first,
                           in_tree[i].second);
          in_tree[i] = in_tree.back();
          in_tree.pop_back();
        }

        if (step % 7U != 0U) {
          continue;
        }
        constexpr auto const MODE = cista::mode::DEEP_CHECK;
        auto buf = cista::serialize<MODE>(t);
        tree_t const* l = nullptr;
        REQUIRE_NOTHROW(l = cista::deserialize<tree_t, MODE>(buf));
        auto expected = std::vector<std::uint32_t>{};
        for (auto const& x : in_tree) {
          expected.push_back(x.second);
        }
        auto found = std::vector<std::uint32_t>{};
        l->search({0.0F, 0.0F}, {50.0F, 50.0F},
                  [&](tree_t::coord_t const&, tree_t::coord_t const&,
                      std::uint32_t const x) {
                    found.push_back(x);
                    return true;
                  });
        std::sort(begin(expected), end(expected));
        std::sort(begin(found), end(found));
        CHECK(found == expected);
      }
    }
  }

#ifndef CISTA_TEST_NO_RAW_SERIALIZATION
  // An entry that is not in use holds no pointer: with ZERO_PADDING, it is 0,
  // which is not how a null pointer is written.
  TEST_CASE("pointers in the entries") {
    struct alignas(16) target {
      std::uint64_t id_, unused_;
    };
    struct entry {
      target* target_;
      std::uint64_t id_;
    };
    using tree_t = cista::raw::rtree<entry, 2U, float, 8U>;
    struct data {
      auto cista_members() { return std::tie(targets_, tree_); }
      cista::raw::indexed_vector<target> targets_;
      tree_t tree_;
    };
    auto const check = [](auto const mode) {
      constexpr auto const MODE = decltype(mode)::value;
      auto const corner = [](std::uint64_t const i) {
        return tree_t::coord_t{static_cast<float>(i), 1.0F};
      };
      auto d = data{};
      for (auto i = std::uint64_t{0U}; i != 100U; ++i) {
        d.targets_.push_back(target{i, 0U});
      }
      for (auto i = std::uint64_t{0U}; i != 100U; ++i) {
        d.tree_.insert(corner(i), corner(i),
                       entry{&d.targets_[static_cast<std::uint32_t>(i)], i});
      }
      for (auto i = std::uint64_t{20U}; i != 80U; ++i) {
        d.tree_.delete_element_with_function(
            corner(i), corner(i),
            [&](tree_t::coord_t const&, tree_t::coord_t const&,
                entry const& e) { return e.id_ == i; });
      }

      // Saved, loaded, saved and loaded again. The position of the targets
      // depends on the address of the buffer, unless it is aligned for them.
      auto buf = serialize_aligned<MODE, alignof(target)>(d);
      auto const saved = buf;
      for (auto round = 0U; round != 2U; ++round) {
        data* l = nullptr;
        REQUIRE_NOTHROW(l = cista::deserialize<data, MODE>(buf));
        auto found = 0U;
        l->tree_.search({0.0F, 0.0F}, {100.0F, 2.0F},
                        [&](tree_t::coord_t const&, tree_t::coord_t const&,
                            entry const& e) {
                          found +=
                              e.target_ ==
                              &l->targets_[static_cast<std::uint32_t>(e.id_)];
                          return true;
                        });
        CHECK(found == 40U);
        // Entries that are not in use do not turn into pointers.
        auto again = serialize_aligned<MODE, alignof(target)>(*l);
        CHECK(again == saved);
        buf = std::move(again);
      }
    };
    using cista::mode;
    check(std::integral_constant<mode, mode::NONE>{});
    check(std::integral_constant<mode, mode::DEEP_CHECK>{});
    check(std::integral_constant<mode, mode::ZERO_PADDING>{});
  }
#endif
}

namespace geometry_test {

template <typename T, std::uint32_t Dims>
using tree = cista::raw::rtree<std::uint32_t, Dims, T>;

// What the functions of a rectangle have to return, one number after the other.
template <typename Rect>
bool intersects(Rect const& a, Rect const& b) {
  for (auto i = 0U; i != a.min_.size(); ++i) {
    if (b.min_[i] > a.max_[i] || b.max_[i] < a.min_[i]) {
      return false;
    }
  }
  return true;
}
template <typename Rect>
bool contains(Rect const& a, Rect const& b) {
  for (auto i = 0U; i != a.min_.size(); ++i) {
    if (b.min_[i] < a.min_[i] || b.max_[i] > a.max_[i]) {
      return false;
    }
  }
  return true;
}

template <typename T>
std::vector<T> special_values() {
  using limits = std::numeric_limits<T>;
  auto v = std::vector<T>{
      T{0}, T{1}, T{2}, T{3}, limits::max(), limits::lowest(), limits::min()};
  if constexpr (std::is_floating_point_v<T>) {
    for (auto const x :
         {T{-0.0}, T{-1.5}, limits::infinity(), -limits::infinity(),
          limits::quiet_NaN(), limits::denorm_min()}) {
      v.push_back(x);
    }
  }
  return v;
}

// Also numbers that are not a number: a comparison with them is false. And
// rectangles whose minimum is larger than their maximum.
template <typename T, std::uint32_t Dims>
void check_rects() {
  using rect = typename tree<T, Dims>::rect;
  auto const values = special_values<T>();
  auto gen = std::mt19937{1U};
  auto const make = [&]() -> rect {
    auto r = rect{};
    for (auto i = 0U; i != Dims; ++i) {
      r.min_[i] = values[gen() % values.size()];
      r.max_[i] = values[gen() % values.size()];
    }
    return r;
  };
  auto n_wrong = 0U;
  for (auto i = 0U; i != 100'000U; ++i) {
    auto const a = make();
    auto const b = make();
    n_wrong += a.intersects(b) == intersects(a, b) ? 0U : 1U;
    n_wrong += a.contains(b) == contains(a, b) ? 0U : 1U;
  }
  CHECK(n_wrong == 0U);
}

// The first of the entries that need the smallest enlargement. The numbers are
// small integers: the result is exact, and there are many ties.
template <typename T, std::uint32_t Dims>
void check_choice() {
  using tree_t = tree<T, Dims>;
  auto gen = std::mt19937{1U};
  auto const make = [&]() -> typename tree_t::rect {
    auto r = typename tree_t::rect{};
    for (auto i = 0U; i != Dims; ++i) {
      r.min_[i] = static_cast<T>(gen() % 10U);
      r.max_[i] = r.min_[i] + static_cast<T>(gen() % 5U);
    }
    return r;
  };
  for (auto run = 0U; run != 2'000U; ++run) {
    auto n = typename tree_t::node{};
    n.count_ = static_cast<decltype(n.count_)>(1U + run % n.rects_.size());
    for (auto i = 0U; i != n.count_; ++i) {
      n.rects_[i] = make();
    }
    auto const inserted = make();
    auto best = 0U;
    auto best_enlargement = std::numeric_limits<double>::max();
    for (auto i = 0U; i != n.count_; ++i) {
      auto area = 1.0;
      auto united_area = 1.0;
      for (auto d = 0U; d != Dims; ++d) {
        auto const& r = n.rects_[i];
        area *= static_cast<double>(r.max_[d] - r.min_[d]);
        united_area *=
            static_cast<double>(std::max(r.max_[d], inserted.max_[d]) -
                                std::min(r.min_[d], inserted.min_[d]));
      }
      if (united_area - area < best_enlargement) {
        best = i;
        best_enlargement = united_area - area;
      }
    }
    CHECK(n.choose_least_enlargement(inserted) == best);
  }
}

// Rectangles with special values.
template <typename T, std::uint32_t Dims, std::uint32_t MaxItems = 64U>
struct random_rects {
  using tree_t = cista::raw::rtree<std::uint32_t, Dims, T, MaxItems>;
  using rect = typename tree_t::rect;

  rect operator()() {
    auto r = rect{};
    for (auto i = 0U; i != Dims; ++i) {
      r.min_[i] = values_[gen_() % values_.size()];
      r.max_[i] = values_[gen_() % values_.size()];
    }
    return r;
  }

  std::vector<T> values_;
  std::mt19937 gen_{1U};
};

// Without the largest numbers: with them, the result of a multiplication and a
// subtraction depends on whether the CPU does both in one step.
template <typename T>
std::vector<T> values_for_areas() {
  using limits = std::numeric_limits<T>;
  return {T{0},
          T{1},
          T{2},
          T{3},
          T{-0.0},
          T{-1.5},
          limits::infinity(),
          -limits::infinity(),
          limits::quiet_NaN()};
}

template <typename T>
bool same_number(T const a, T const b) {
  return std::memcmp(&a, &b, sizeof(T)) == 0;
}

// If one of two numbers is not a number, or if both are zeros with different
// signs, it matters which one comes first.
template <typename T, std::uint32_t Dims>
void check_expand() {
  auto make = random_rects<T, Dims>{special_values<T>()};
  auto n_wrong = 0U;
  for (auto i = 0U; i != 100'000U; ++i) {
    auto const a = make();
    auto const b = make();
    auto r = a;
    r.expand(b);
    for (auto d = 0U; d != Dims; ++d) {
      n_wrong +=
          same_number<T>(r.min_[d], std::min(a.min_[d], b.min_[d])) &&
                  same_number<T>(r.max_[d], std::max(a.max_[d], b.max_[d]))
              ? 0U
              : 1U;
    }
  }
  CHECK(n_wrong == 0U);
}

// An area can be infinite or not a number.
template <typename T, std::uint32_t Dims>
void check_choice_of_special_values() {
  auto make = random_rects<T, Dims>{values_for_areas<T>()};
  using tree_t = typename decltype(make)::tree_t;
  auto n_wrong = 0U;
  for (auto run = 0U; run != 20'000U; ++run) {
    auto n = typename tree_t::node{};
    n.count_ = static_cast<decltype(n.count_)>(run % (n.rects_.size() + 1U));
    for (auto& r : n.rects_) {  // Also those that are not in use.
      r = make();
    }
    auto const inserted = make();
    auto best = 0U;
    auto best_enlargement = std::numeric_limits<T>::max();
    for (auto i = 0U; i != n.count_; ++i) {
      auto const x = static_cast<T>(n.rects_[i].united_area(inserted) -
                                    n.rects_[i].area());
      if (x < best_enlargement) {
        best = i;
        best_enlargement = x;
      }
    }
    n_wrong += n.choose_least_enlargement(inserted) == best ? 0U : 1U;
  }
  CHECK(n_wrong == 0U);
}

// Visits the entries one after the other. Returns false if it was stopped.
template <typename Tree, typename Fn>
bool search_one_by_one(Tree const& t, typename Tree::node_idx_t const idx,
                       typename Tree::rect const& r, Fn&& fn) {
  auto const& n = t.get_node(idx);
  for (auto i = 0U; i != n.count_; ++i) {
    if (!intersects(n.rects_[i], r)) {
      continue;
    }
    if (n.kind_ == Tree::kind::kLeaf
            ? !fn(n.data_[i])
            : !search_one_by_one(t, n.children_[i], r, fn)) {
      return false;
    }
  }
  return true;
}

// The same entries in the same order, wherever the search stops.
template <typename T, std::uint32_t Dims, std::uint32_t MaxItems>
void check_search() {
  using tree_t = cista::raw::rtree<std::uint32_t, Dims, T, MaxItems>;
  auto gen = std::mt19937{1U};
  auto const number = [&](unsigned const n) {
    return static_cast<T>(gen() % n);
  };
  auto special = random_rects<T, Dims, MaxItems>{special_values<T>()};
  auto const make = [&](unsigned const size) -> typename tree_t::rect {
    auto r = typename tree_t::rect{};
    for (auto d = 0U; d != Dims; ++d) {
      r.min_[d] = number(1'000U);
      r.max_[d] = r.min_[d] + number(size);
    }
    return r;
  };

  auto n_wrong = 0U;
  auto n_found = 0U;
  auto t = tree_t{};
  // At first, the tree is a single leaf with every possible number of entries.
  for (auto i = 0U; i != 3'000U; ++i) {
    auto const r = i % 50U == 49U ? special() : make(20U);
    t.insert(r.min_, r.max_, i);
    if (i > MaxItems && i % 7U != 0U) {
      continue;
    }
    auto const q = i % 4U == 0U ? special() : make(i % 4U == 1U ? 1'000U : 50U);
    for (auto const stop_after : {1U, 2U, 1U + i % 40U, 1'000'000U}) {
      auto expected = std::vector<std::uint32_t>{};
      search_one_by_one(t, t.m_.root_, q, [&](std::uint32_t const x) {
        expected.push_back(x);
        return expected.size() != stop_after;
      });
      auto found = std::vector<std::uint32_t>{};
      auto n_wrong_rects = 0U;
      t.search(q.min_, q.max_,
               [&](typename tree_t::coord_t const& min,
                   typename tree_t::coord_t const& max, std::uint32_t const x) {
                 n_wrong_rects +=
                     intersects(typename tree_t::rect{min, max}, q) ? 0U : 1U;
                 found.push_back(x);
                 return found.size() != stop_after;
               });
      n_wrong += found == expected && n_wrong_rects == 0U ? 0U : 1U;
      n_found += static_cast<unsigned>(found.size());
    }
  }
  CHECK(n_wrong == 0U);
  CHECK(n_found > 5'000U);
}

// The nodes and their entries, after many changes. The numbers are small
// integers, so that every build calculates the same areas.
template <typename T, std::uint32_t Dims, std::uint32_t MaxItems>
std::uint64_t hash_of_tree() {
  using tree_t = cista::raw::rtree<std::uint32_t, Dims, T, MaxItems>;
  struct entry {
    typename tree_t::rect rect_;
    std::uint32_t id_;
  };
  auto gen = std::mt19937{1U};
  auto t = tree_t{};
  auto entries = std::vector<entry>{};
  for (auto i = 0U; i != 10'000U; ++i) {
    if (!entries.empty() && gen() % 4U == 0U) {
      auto& e = entries[gen() % entries.size()];
      t.delete_element(e.rect_.min_, e.rect_.max_, e.id_);
      e = entries.back();
      entries.pop_back();
    } else {
      auto e = entry{{}, i};
      for (auto d = 0U; d != Dims; ++d) {
        // First points that come and go, then lines at the border.
        e.rect_.min_[d] = static_cast<T>(i < 7'000U ? gen() % 200U : i % 250U);
        e.rect_.max_[d] = e.rect_.min_[d] + static_cast<T>(gen() % 5U);
      }
      t.insert(e.rect_.min_, e.rect_.max_, e.id_);
      entries.push_back(e);
    }
  }

  auto h = std::uint64_t{14695981039346656037ULL};
  auto const add = [&](std::uint64_t const x) {
    h = (h ^ x) * 1099511628211ULL;
  };
  auto const add_rect = [&](typename tree_t::rect const& r) {
    for (auto d = 0U; d != Dims; ++d) {
      add(static_cast<std::uint64_t>(r.min_[d]));
      add(static_cast<std::uint64_t>(r.max_[d]));
    }
  };
  add_rect(t.m_.rect_);
  add(t.m_.count_);
  add(t.m_.height_);
  add(cista::to_idx(t.m_.root_));
  add(cista::to_idx(t.m_.free_list_));
  for (auto const& n : t.nodes_) {
    add(n.count_);
    add(static_cast<std::uint64_t>(n.kind_));
    for (auto i = 0U; i != n.n_entries(); ++i) {
      add_rect(n.rects_[i]);
      add(n.kind_ == tree_t::kind::kLeaf
              ? std::uint64_t{n.data_[i]}
              : std::uint64_t{cista::to_idx(n.children_[i])});
    }
  }
  return h;
}

}  // namespace geometry_test

TEST_CASE("rtree: rectangles are compared number by number") {
  geometry_test::check_rects<float, 2U>();
  geometry_test::check_rects<float, 1U>();
  geometry_test::check_rects<float, 3U>();
  geometry_test::check_rects<double, 2U>();
  geometry_test::check_rects<std::int32_t, 2U>();
}

TEST_CASE("rtree: the entry with the least enlargement") {
  geometry_test::check_choice<float, 2U>();
  geometry_test::check_choice<float, 3U>();
  geometry_test::check_choice<double, 2U>();
  geometry_test::check_choice<std::int32_t, 2U>();
}

TEST_CASE("rtree: the least enlargement with special values") {
  geometry_test::check_choice_of_special_values<float, 2U>();
  geometry_test::check_choice_of_special_values<float, 3U>();
  geometry_test::check_choice_of_special_values<double, 2U>();
}

// If no entry needs less than the largest number, it is the first one.
TEST_CASE("rtree: the largest possible enlargement") {
  using tree_t = geometry_test::tree<float, 2U>;
  constexpr auto const kMax = std::numeric_limits<float>::max();
  constexpr auto const kInf = std::numeric_limits<float>::infinity();
  auto n = tree_t::node{};
  n.count_ = 6U;
  n.rects_[0U] = tree_t::rect{{0.0F, 0.0F}, {0.0F, kInf}};
  for (auto i = 1U; i != 6U; ++i) {
    n.rects_[i] = tree_t::rect{{0.0F, 0.0F}, {0.0F, 0.0F}};
  }
  auto const inserted = tree_t::rect{{0.0F, 0.0F}, {kMax, 1.0F}};
  REQUIRE(n.rects_[1U].united_area(inserted) - n.rects_[1U].area() == kMax);
  CHECK(n.choose_least_enlargement(inserted) == 0U);
}

TEST_CASE("rtree: a rectangle grows number by number") {
  geometry_test::check_expand<float, 2U>();
  geometry_test::check_expand<float, 3U>();
  geometry_test::check_expand<double, 2U>();
  geometry_test::check_expand<std::int32_t, 2U>();
}

TEST_CASE("rtree: search visits the entries one after the other") {
  geometry_test::check_search<float, 2U, 64U>();
  geometry_test::check_search<float, 2U, 13U>();
  geometry_test::check_search<float, 2U, 150U>();
  geometry_test::check_search<float, 3U, 64U>();
  geometry_test::check_search<double, 2U, 64U>();
}

// Deleting does not leave such a leaf, but it can be loaded.
TEST_CASE("rtree: search continues behind a leaf without entries") {
  using tree_t = geometry_test::tree<float, 2U>;
  auto t = tree_t{};
  for (auto i = 0U; i != 1'000U; ++i) {
    auto const x = static_cast<float>(i);
    t.insert({x, x}, {x, x}, i);
  }
  auto& root = t.get_node(t.m_.root_);
  REQUIRE(root.kind_ == tree_t::kind::kBranch);
  REQUIRE(root.count_ > 2U);
  auto expected = std::size_t{1'000U};
  for (auto const i : {0U, root.count_ - 1U}) {
    auto& leaf = t.get_node(root.children_[i]);
    REQUIRE(leaf.kind_ == tree_t::kind::kLeaf);
    expected -= leaf.count_;
    leaf.count_ = 0U;
    auto n_found = std::size_t{0U};
    t.search(
        {0.0F, 0.0F}, {1'000.0F, 1'000.0F},
        [&](tree_t::coord_t const&, tree_t::coord_t const&, std::uint32_t) {
          ++n_found;
          return true;
        });
    CHECK(n_found == expected);
  }
}

namespace deep_tree_test {

using tree = cista::offset::rtree<std::uint32_t, 2U, float, 4U>;

// A subtree where every node on the way to the first entry is full, if is_full.
// All others have one entry.
tree::node_idx_t add_subtree(tree& t, unsigned const height,
                             bool const is_full) {
  auto const idx =
      t.node_new(height == 1U ? tree::kind::kLeaf : tree::kind::kBranch);
  auto const n = is_full ? 4U : 1U;
  for (auto i = 0U; i != n; ++i) {
    if (height == 1U) {
      t.get_node(idx).data_[i] = t.m_.count_++;
    } else {
      auto const child = add_subtree(t, height - 1U, is_full && i == 0U);
      t.get_node(idx).children_[i] = child;
    }
    t.get_node(idx).rects_[i] = tree::rect{{0.0F, 0.0F}, {3.0F, 3.0F}};
  }
  t.get_node(idx).count_ = n;
  return idx;
}

std::vector<unsigned char> saved_tree(unsigned const height,
                                      bool const is_full) {
  auto t = tree{};
  t.m_.root_ = add_subtree(t, height, is_full);
  t.m_.height_ = height;
  t.m_.rect_ = tree::rect{{0.0F, 0.0F}, {3.0F, 3.0F}};
  return cista::serialize(t);
}

unsigned count(tree const& t) {
  auto n = 0U;
  t.search({0.0F, 0.0F}, {3.0F, 3.0F},
           [&](tree::coord_t const&, tree::coord_t const&, std::uint32_t) {
             ++n;
             return true;
           });
  return n;
}

}  // namespace deep_tree_test

// m_.path_hint_ has 16 levels. One more entry, and the tree has more.
TEST_CASE("rtree: a tree with more levels than path hints") {
  using namespace deep_tree_test;
  auto buf = saved_tree(17U, true);
  auto t = tree{*cista::deserialize<tree>(buf)};
  auto const n = t.m_.count_;
  REQUIRE(count(t) == n);

  for (auto i = 0U; i != 100U; ++i) {
    t.insert({1.0F, 1.0F}, {2.0F, 2.0F}, 1'000U + i);
  }
  CHECK(t.m_.height_ > 17U);
  CHECK(t.cista_is_consistent());
  CHECK(count(t) == n + 100U);

  auto again = cista::serialize(t);
  auto& copy = *cista::deserialize<tree>(again);
  for (auto i = 0U; i != 100U; ++i) {
    copy.delete_element({1.0F, 1.0F}, {2.0F, 2.0F}, 1'000U + i);
  }
  CHECK(copy.cista_is_consistent());
  CHECK(count(copy) == n);
}

TEST_CASE("rtree: the number of levels that can be loaded") {
  using namespace deep_tree_test;
  auto buf = saved_tree(64U, false);
  CHECK_NOTHROW(cista::deserialize<tree>(buf));
  buf = saved_tree(65U, false);
  CHECK_THROWS(cista::deserialize<tree>(buf));
}

// A change of these numbers means that the same entries are saved in another
// tree.
TEST_CASE("rtree: the same changes lead to the same tree") {
  using geometry_test::hash_of_tree;
  CHECK(hash_of_tree<float, 2U, 64U>() == 13610752111975513736ULL);
  CHECK(hash_of_tree<float, 2U, 10U>() == 287301699788272351ULL);
  CHECK(hash_of_tree<float, 2U, 130U>() == 16111972357572552855ULL);
  CHECK(hash_of_tree<float, 3U, 64U>() == 14518333995489038085ULL);
  CHECK(hash_of_tree<double, 2U, 64U>() == 13610752111975513736ULL);
}
