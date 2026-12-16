/**
 ******************************************************************************
 * @file    rbtree.h
 * @author  MDZ
 * @version 0.1.0
 * @brief   dm Linux 内核风格侵入式红黑树公开契约（零堆分配、64 位每节点精确 24 字节）。
 ******************************************************************************
 */
#ifndef DM_RBTREE_H
#define DM_RBTREE_H

#include <stddef.h>
#include <stdint.h>
#include <dm/type.h>
#include <dm/list.h>

#ifdef __cplusplus
extern "C"
{
#endif

/**
 * @brief 侵入式红黑树节点（嵌入到业务结构体中，零额外堆分配）。
 *        uParentColor 的 bit 0 存放颜色（0=RED, 1=BLACK），高位存放自然对齐的父节点指针。
 */
typedef struct dm_rb_node
{
  uintptr_t uParentColor;      /* bit 0: 节点颜色; 高位: 父节点指针 */
  struct dm_rb_node *pstRight; /* 右子节点指针 */
  struct dm_rb_node *pstLeft;  /* 左子节点指针 */
} dm_rb_node_st;

/**
 * @brief 红黑树根节点包装结构。
 */
typedef struct dm_rb_root
{
  dm_rb_node_st *pstNode; /* 根节点指针（空树为 NULL） */
} dm_rb_root_st;

/* 编译期校验：指针位宽、对齐与紧凑 3 指针尺寸（64 位精确 24 字节） */
#ifdef __cplusplus
#define DM__RB_STATIC_ASSERT(cond, msg) static_assert((cond), msg)
#define DM__RB_ALIGNOF(type) alignof(type)
#else
#define DM__RB_STATIC_ASSERT(cond, msg) _Static_assert((cond), msg)
#define DM__RB_ALIGNOF(type) _Alignof(type)
#endif

DM__RB_STATIC_ASSERT(sizeof(uintptr_t) == sizeof(void *),
                     "uintptr_t must match pointer size for dm_rb_node_st");
DM__RB_STATIC_ASSERT(DM__RB_ALIGNOF(dm_rb_node_st) >= 2u,
                     "dm_rb_node_st must be at least 2-byte aligned for color bit");
DM__RB_STATIC_ASSERT(sizeof(dm_rb_node_st) == (3u * sizeof(void *)),
                     "dm_rb_node_st must occupy exactly 3 pointer words");

#undef DM__RB_STATIC_ASSERT
#undef DM__RB_ALIGNOF

/* 静态初始化空树根 */
#define DM_RB_ROOT_INIT {NULL}

/* 判断红黑树是否为空 */
#define DM_RB_EMPTY_ROOT(pstRoot) (NULL == (pstRoot)->pstNode)

/* 由嵌入节点指针反推宿主结构体指针（复用 dm_container_of） */
#define DM_RB_ENTRY(ptr, type, member) dm_container_of(ptr, type, member)

/* 将节点标记为"未挂入任何树"的空闲态（父指针指向自身，树中合法节点永不自指） */
#define DM_RB_CLEAR_NODE(pstNode) ((pstNode)->uParentColor = (uintptr_t)(pstNode))

/* 判断节点是否处于空闲/已清除态 */
#define DM_RB_EMPTY_NODE(pstNode) ((pstNode)->uParentColor == (uintptr_t)(pstNode))

/**
 * @brief 将新节点挂接到查找定位出的目标槽位（默认置红），随后须调用 dm_rb_insert_color 复衡。
 * @param pstNode  待挂接新节点
 * @param pstParent 目标父节点（插为根时为 NULL）
 * @param ppstLink 指向父节点 pstLeft/pstRight 或根 pstRoot->pstNode 的槽位指针
 */
static inline void dm_rb_link_node(dm_io dm_rb_node_st *pstNode, dm_in dm_rb_node_st *pstParent,
                                   dm_io dm_rb_node_st **ppstLink)
{
  if ((NULL == pstNode) || (NULL == ppstLink))
  {
    return;
  }
  pstNode->uParentColor = (uintptr_t)pstParent;
  pstNode->pstLeft = NULL;
  pstNode->pstRight = NULL;
  *ppstLink = pstNode;
  return;
}

/**
 * @brief 插入节点后恢复红黑树五性质（须在 dm_rb_link_node 之后调用）。
 */
void dm_rb_insert_color(dm_io dm_rb_node_st *pstNode, dm_io dm_rb_root_st *pstRoot);

/**
 * @brief 从红黑树中删除指定节点并维持红黑平衡（不释放节点内存）。
 */
void dm_rb_erase(dm_io dm_rb_node_st *pstNode, dm_io dm_rb_root_st *pstRoot);

/**
 * @brief 返回树中最小节点（中序首节点），空树或 NULL 返回 NULL。
 */
dm_rb_node_st *dm_rb_first(dm_in const dm_rb_root_st *pstRoot);

/**
 * @brief 返回树中最大节点（中序尾节点），空树或 NULL 返回 NULL。
 */
dm_rb_node_st *dm_rb_last(dm_in const dm_rb_root_st *pstRoot);

/**
 * @brief 返回给定节点的中序后继节点，无后继或空/空闲节点返回 NULL。
 */
dm_rb_node_st *dm_rb_next(dm_in const dm_rb_node_st *pstNode);

/**
 * @brief 返回给定节点的中序前驱节点，无前驱或空/空闲节点返回 NULL。
 */
dm_rb_node_st *dm_rb_prev(dm_in const dm_rb_node_st *pstNode);

/**
 * @brief 用新节点原地替换树中同键旧节点（O(1) 无需重新平衡；调用方须保证键序不变）。
 */
void dm_rb_replace_node(dm_io dm_rb_node_st *pstVictim, dm_io dm_rb_node_st *pstNew,
                        dm_io dm_rb_root_st *pstRoot);

#ifdef __cplusplus
}
#endif

#endif /* DM_RBTREE_H */
