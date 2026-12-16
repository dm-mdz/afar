/**
 ******************************************************************************
 * @file    hash.h
 * @author  MDZ
 * @version 0.0.0.1
 * @brief   dm 链地址法通用哈希表（内联头文件实现）。
 ******************************************************************************
 */
#ifndef DM_HASH_H
#define DM_HASH_H

#include <stddef.h> /* 提供 size_t 类型定义 */
#include <dm/type.h>
#include <dm.h>
#include <dm/list.h>

#ifdef __cplusplus
extern "C"
{
#endif

/**
 ******************************************************************************
 * @brief   DM Hash Table
 * @author  MDZ
 * @version 0.0.0.1
 * @date 2025.12.31
 ******************************************************************************
 * @note    Hash table implementation with linked list collision resolution.
 *          Each bucket contains a circular linked list of hash nodes.
 *
 *          -------------------
 *          | 0 |-> node1->node2
 *          -------------------
 *          | 1 |-> node3
 *          -------------------
 *          | 2 |-> NULL
 *          -------------------
 *          |...|
 *          -------------------
 *          | n |-> node4->node5->node6
 *          -------------------
 *
 ******************************************************************************
 */

/**
 * @brief 哈希表节点结构
 */
typedef struct dm_hash_node
{
  dm_list_node_st stNode; /* 链表节点 */
  uint32 key;             /* 键值 */
  void *value;            /* 值指针 */
} dm_hash_node_st;

/**
 * @brief 哈希表结构
 */
typedef struct dm_hash_table
{
  dm_list_st *pstBuckets;           /* 桶数组，每个桶是一个链表 */
  uint32 size;                      /* 桶数量 */
  uint32 count;                     /* 节点数量 */
  uint32 (*pfHashFunc)(uint32 key); /* 哈希函数指针 */
} dm_hash_table_st;

/**
 * @brief 从节点指针获取哈希节点指针
 * @param pstNode 链表节点指针
 * @return 哈希节点指针
 */
#define DM_HASH_NODE_ENTRY(pstNode) dm_container_of(pstNode, dm_hash_node_st, stNode)

/**
 * @brief 默认哈希函数(内部)
 * @param key 输入键值
 * @return 哈希值
 */
static inline uint32 dm__hash_default_func(dm_in uint32 key)
{
  /* Jenkins One-At-A-Time Hash */
  key = (key + 0x7ed55d16u) + (key << 12u);
  key = (key ^ 0xc761c23cu) ^ (key >> 19u);
  key = (key + 0x165667b1u) + (key << 5u);
  key = (key + 0xd3a2646cu) ^ (key << 9u);
  key = (key + 0xfd7046c5u) + (key << 3u);
  key = (key ^ 0xb55a4f09u) ^ (key >> 16u);
  return key;
}

/**
 * @brief 初始化哈希表
 * @param pstTable 哈希表指针
 * @param size 桶数量
 * @param pfHashFunc 自定义哈希函数(可为NULL，使用默认函数)
 * @return DM_SUCCESS成功，其他失败
 */
static inline int dm_hash_init(dm_out dm_hash_table_st *pstTable, dm_in uint32 size,
                               dm_in uint32 (*pfHashFunc)(uint32 key))
{
  if (pstTable == NULL || size == 0)
  {
    return DM_INVALID;
  }

  /* 分配桶数组 */
  pstTable->pstBuckets =
      (dm_list_st *)dm_malloc_tag(sizeof(dm_list_st) * size, DM_MEM_TAG_INFRA_HASH);
  if (pstTable->pstBuckets == NULL)
  {
    return DM_ALLOC;
  }

  /* 初始化每个桶 */
  uint32 i;
  for (i = 0; i < size; i++)
  {
    dm_list_init(&pstTable->pstBuckets[i]);
  }

  pstTable->size = size;
  pstTable->count = 0;
  pstTable->pfHashFunc = (pfHashFunc != NULL) ? pfHashFunc : dm__hash_default_func;

  return DM_SUCCESS;
}

/**
 * @brief 计算键值的哈希值(内部)
 * @param pstTable 哈希表指针
 * @param key 键值
 * @return 哈希值
 */
static inline uint32 dm__hash_value(dm_in const dm_hash_table_st *pstTable, dm_in uint32 key)
{
  if (pstTable == NULL || pstTable->pfHashFunc == NULL)
  {
    return dm__hash_default_func(key);
  }
  return pstTable->pfHashFunc(key);
}

/**
 * @brief 计算键值的桶索引(内部)
 * @param pstTable 哈希表指针
 * @param key 键值
 * @return 桶索引
 */
static inline uint32 dm__hash_index(dm_in const dm_hash_table_st *pstTable, dm_in uint32 key)
{
  if (pstTable == NULL || pstTable->size == 0)
  {
    return 0;
  }
  return dm__hash_value(pstTable, key) % pstTable->size;
}

/**
 * @brief 创建哈希节点(内部)
 * @param key 键值
 * @param value 值指针
 * @return 哈希节点指针，失败返回NULL
 */
static inline dm_hash_node_st *dm__hash_create_node(dm_in uint32 key, dm_in void *value)
{
  dm_hash_node_st *pstNode =
      (dm_hash_node_st *)dm_malloc_tag(sizeof(dm_hash_node_st), DM_MEM_TAG_INFRA_HASH);
  if (pstNode == NULL)
  {
    return NULL;
  }

  dm_list_node_init(&pstNode->stNode);
  pstNode->key = key;
  pstNode->value = value;

  return pstNode;
}

/**
 * @brief 向哈希表中添加节点(内部)
 * @param pstTable 哈希表指针
 * @param pstNode 哈希节点指针
 * @return DM_SUCCESS成功，其他失败
 */
static inline int dm__hash_add_node(dm_io dm_hash_table_st *pstTable,
                                    dm_io dm_hash_node_st *pstNode)
{
  if (pstTable == NULL || pstNode == NULL || pstTable->pstBuckets == NULL)
  {
    return DM_INVALID;
  }

  /* 计算桶索引 */
  uint32 index = dm__hash_index(pstTable, pstNode->key);

  /* 添加节点到桶的头部 */
  dm_list_add_head(&pstTable->pstBuckets[index], &pstNode->stNode);
  pstTable->count++;

  return DM_SUCCESS;
}

/**
 * @brief 向哈希表中添加键值对
 * @param pstTable 哈希表指针
 * @param key 键值
 * @param value 值指针
 * @return DM_SUCCESS成功，其他失败
 */
static inline int dm_hash_add(dm_io dm_hash_table_st *pstTable, dm_in uint32 key, dm_in void *value)
{
  dm_hash_node_st *pstNode = dm__hash_create_node(key, value);
  if (pstNode == NULL)
  {
    return DM_ALLOC;
  }

  int ret = dm__hash_add_node(pstTable, pstNode);
  if (ret != DM_SUCCESS)
  {
    dm_free_tag(pstNode);
  }

  return ret;
}

/**
 * @brief 从哈希表中查找节点(内部)
 * @param pstTable 哈希表指针
 * @param key 键值
 * @return 哈希节点指针，未找到返回NULL
 */
static inline dm_hash_node_st *dm__hash_find_node(dm_in const dm_hash_table_st *pstTable,
                                                  dm_in uint32 key)
{
  if (pstTable == NULL || pstTable->pstBuckets == NULL)
  {
    return NULL;
  }

  /* 计算桶索引 */
  uint32 index = dm__hash_index(pstTable, key);

  /* 在桶中查找节点 */
  dm_list_node_st *pstListNode;
  DM_LIST_FOREACH(&pstTable->pstBuckets[index], pstListNode)
  {
    dm_hash_node_st *pstNode = DM_HASH_NODE_ENTRY(pstListNode);
    if (pstNode->key == key)
    {
      return pstNode;
    }
  }

  return NULL;
}

/**
 * @brief 从哈希表中查找值
 * @param pstTable 哈希表指针
 * @param key 键值
 * @return 值指针，未找到返回NULL
 */
static inline void *dm_hash_find(dm_in const dm_hash_table_st *pstTable, dm_in uint32 key)
{
  dm_hash_node_st *pstNode = dm__hash_find_node(pstTable, key);
  if (pstNode == NULL)
  {
    return NULL;
  }
  return pstNode->value;
}

/**
 * @brief 从哈希表中删除节点(内部)
 * @param pstTable 哈希表指针
 * @param pstNode 哈希节点指针
 * @return DM_SUCCESS成功，其他失败
 */
static inline int dm__hash_del_node(dm_io dm_hash_table_st *pstTable,
                                    dm_io dm_hash_node_st *pstNode)
{
  if (pstTable == NULL || pstNode == NULL || pstTable->pstBuckets == NULL)
  {
    return DM_INVALID;
  }

  /* 从链表中删除节点 */
  dm_list_del_node(&pstNode->stNode);
  pstTable->count--;

  return DM_SUCCESS;
}

/**
 * @brief 从哈希表中删除键值对
 * @param pstTable 哈希表指针
 * @param key 键值
 * @param pfFree 自定义释放函数(可为NULL)
 * @return DM_SUCCESS成功，其他失败
 */
static inline int dm_hash_del(dm_io dm_hash_table_st *pstTable, dm_in uint32 key,
                              dm_in void (*pfFree)(void *))
{
  dm_hash_node_st *pstNode = dm__hash_find_node(pstTable, key);
  if (pstNode == NULL)
  {
    return DM_INVALID;
  }

  /* 释放值 */
  if (pfFree != NULL && pstNode->value != NULL)
  {
    pfFree(pstNode->value);
  }

  /* 从哈希表中删除节点 */
  int ret = dm__hash_del_node(pstTable, pstNode);
  if (ret != DM_SUCCESS)
  {
    return ret;
  }

  /* 释放节点内存 */
  dm_free_tag(pstNode);

  return DM_SUCCESS;
}

/**
 * @brief 销毁哈希表
 * @param pstTable 哈希表指针
 * @param pfFree 自定义释放函数(可为NULL)
 */
static inline void dm_hash_destroy(dm_io dm_hash_table_st *pstTable, dm_in void (*pfFree)(void *))
{
  if (pstTable == NULL || pstTable->pstBuckets == NULL)
  {
    return;
  }

  dm_hash_node_st *pstNode;
  dm_list_node_st *pstListNode;
  dm_list_node_st *pstNextListNode;
  uint32 index;

  /* 遍历所有桶 */
  for (index = 0; index < pstTable->size; index++)
  {
    dm_list_st *pstBucket = &pstTable->pstBuckets[index];

    /* 安全遍历链表，避免删除节点时出现问题 */
    DM_LIST_FOREACH_SAFE(pstBucket, pstListNode, pstNextListNode)
    {
      pstNode = DM_HASH_NODE_ENTRY(pstListNode);

      /* 释放值 */
      if (pfFree != NULL && pstNode->value != NULL)
      {
        pfFree(pstNode->value);
      }

      /* 从链表中删除节点 */
      dm_list_del_node(pstListNode);

      /* 释放节点内存 */
      dm_free_tag(pstNode);
    }
  }

  /* 释放桶数组 */
  dm_free_tag(pstTable->pstBuckets);
  pstTable->pstBuckets = NULL;
  pstTable->size = 0;
  pstTable->count = 0;
  pstTable->pfHashFunc = NULL;
}

/**
 * @brief 获取哈希表中的节点数量
 * @param pstTable 哈希表指针
 * @return 节点数量
 */
static inline uint32 dm_hash_count(dm_in const dm_hash_table_st *pstTable)
{
  if (pstTable == NULL)
  {
    return 0;
  }
  return pstTable->count;
}

/**
 * @brief 检查哈希表是否为空
 * @param pstTable 哈希表指针
 * @return true为空，false不为空
 */
static inline bool_t dm_hash_is_empty(dm_in const dm_hash_table_st *pstTable)
{
  return (dm_hash_count(pstTable) == 0);
}

/**
 * @brief 遍历哈希表的宏定义
 * @param pstTable 哈希表指针
 * @param pstNode 节点指针
 * @param index 桶索引变量
 * @param pstListNode 链表节点指针(临时变量)
 */
#define DM_HASH_FOREACH(pstTable, pstNode, index, pstListNode)                                     \
  for ((index) = 0u; (index) < (pstTable)->size; (index)++)                                        \
    for ((pstListNode) = (pstTable)->pstBuckets[(index)].stHead.pstNext;                           \
         ((pstListNode) != &((pstTable)->pstBuckets[(index)].stHead)) &&                           \
         (((pstNode) = DM_HASH_NODE_ENTRY(pstListNode)), 1);                                       \
         (pstListNode) = dm_list_next(pstListNode))

/**
 * @brief 安全遍历哈希表的宏定义
 * @param pstTable 哈希表指针
 * @param pstNode 节点指针
 * @param index 桶索引变量
 * @param pstListNode 链表节点指针(临时变量)
 * @param pstNextListNode 下一个链表节点指针(临时变量)
 */
#define DM_HASH_FOREACH_SAFE(pstTable, pstNode, index, pstListNode, pstNextListNode)               \
  for ((index) = 0u; (index) < (pstTable)->size; (index)++)                                        \
    for ((pstListNode) = (pstTable)->pstBuckets[(index)].stHead.pstNext,                           \
        (pstNextListNode) = dm_list_next(pstListNode);                                             \
         ((pstListNode) != &((pstTable)->pstBuckets[(index)].stHead)) &&                           \
         (((pstNode) = DM_HASH_NODE_ENTRY(pstListNode)), 1);                                       \
         (pstListNode) = (pstNextListNode), (pstNextListNode) = dm_list_next(pstNextListNode))

#ifdef __cplusplus
}
#endif

#endif // DM_HASH_H
