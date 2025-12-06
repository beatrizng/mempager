# Paginador de Memória Virtual

Implementação de um paginador de memória virtual para gerenciamento de quadros de memória física e implementação de memória virtual, similar aos gerenciadores de memória virtual em sistemas operacionais modernos.

## Estrutura do Projeto

```
mempager/
├── src/
│   ├── pager.c          # Implementação do paginador (seu código)
│   ├── pager.h          # Cabeçalho do paginador
│   ├── mmu.c            # Gerenciador de memória (infraestrutura)
│   ├── mmu.h            # Cabeçalho do MMU
│   ├── uvm.c            # Gerenciador de memória do usuário
│   └── uvm.h            # Cabeçalho do UVM
├── mempager-tests/      # Bateria de testes
│   ├── test1.c - test12.c
│   └── tests.spec       # Especificação dos testes
├── Makefile             # Build do projeto
├── grade.sh             # Script de avaliação
└── test_single.sh       # Script para testar um caso individual
```

## Funcionalidades Implementadas

### Funções do Paginador

- **`pager_init`**: Inicializa estruturas de dados do paginador
- **`pager_create`**: Inicializa recursos para um novo processo
- **`pager_extend`**: Aloca uma nova página de memória (alocação lazy)
- **`pager_fault`**: Trata falhas de página com algoritmo de segunda chance
- **`pager_syslog`**: Imprime conteúdo da memória em hexadecimal
- **`pager_destroy`**: Libera recursos de um processo

### Características

- ✅ **Thread-safe**: Todas as operações protegidas por mutexes
- ✅ **Determinístico**: Sempre escolhe o primeiro frame/bloco disponível
- ✅ **Alocação lazy**: Frames alocados apenas quando necessário
- ✅ **Algoritmo de segunda chance**: Para reposição de páginas
- ✅ **Minimização de trabalho**: Prioriza page fault < zero_fill < disk_write

## Compilação

```bash
make clean
make
```

Isso irá compilar:
- `bin/mmu`: Executável da infraestrutura de memória
- `bin/test1` a `bin/test12`: Programas de teste

## Execução dos Testes

### Executar todos os testes:
```bash
./grade.sh
```

### Executar um teste específico:
```bash
chmod +x test_single.sh
./test_single.sh 1
```

## Requisitos

- GCC com suporte a C99
- Make
- pthread (geralmente incluído no sistema)
- Linux/Unix (ou WSL no Windows)

## Como Testar

Consulte os guias:
- `QUICK_START.md` - Início rápido
- `TESTE.md` - Opções de teste em Linux online
- `PUSH_GITHUB.md` - Como fazer push para GitHub

## Algoritmo de Segunda Chance

O paginador implementa o algoritmo de segunda chance (clock) para reposição de páginas:

1. Mantém um bit de referência para cada página
2. Quando precisa evictar, percorre frames em ordem circular
3. Se bit de referência = 1: limpa o bit e dá segunda chance
4. Se bit de referência = 0: evicta a página
5. Usa controle de permissões para detectar acessos

## Estruturas de Dados

- **Frame tracking**: Rastreia quais frames estão livres/alocados
- **Page tracking**: Mantém informações sobre cada página virtual
- **Process tracking**: Lista de páginas por processo
- **Disk block tracking**: Gerencia blocos de disco disponíveis

## Notas de Implementação

- Páginas são alocadas consecutivamente a partir de `UVM_BASEADDR` (0x60000000)
- Novas páginas são zero-filled apenas quando acessadas pela primeira vez
- Páginas são salvas em disco quando evictadas
- `pager_syslog` valida endereços e torna páginas residentes se necessário

## Licença

Este é um trabalho acadêmico para a disciplina de Sistemas Operacionais.

