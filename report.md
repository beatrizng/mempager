<!-- LTeX: language=pt-BR -->

# PAGINADOR DE MEMÓRIA -- RELATÓRIO

1. Termo de compromisso

    Ao entregar este documento preenchiso, os membros do grupo afirmam que todo o código desenvolvido para este trabalho é de autoria própria.  Exceto pelo material listado no item 3 deste relatório, os membros do grupo afirmam não ter copiado material da Internet nem ter obtido código de terceiros.

2. Membros do grupo e alocação de esforço

    Preencha as linhas abaixo com o nome e o email dos integrantes do grupo.  Substitua marcadores `XX` pela contribuição de cada membro do grupo no desenvolvimento do trabalho (os valores devem somar 100%).

    * Nome1 <email1> XX%
    * Nome2 <email2> XX%

3. Referências bibliográficas

4. Detalhes de implementação

    1. Descreva e justifique as estruturas de dados utilizadas em sua solução.

    A solução utiliza quatro estruturas de dados principais para gerenciar o estado do paginador:

    **a) `frame_info_t` - Gerenciamento de Frames Físicos:**
    ```c
    typedef struct {
        int free;              /* 1 if frame is free, 0 if allocated */
        pid_t pid;             /* Process using this frame (if allocated) */
        void *vaddr;           /* Virtual address mapped to this frame */
    } frame_info_t;
    ```
    Esta estrutura é armazenada em um array `frames[]` de tamanho `nframes`. Cada elemento representa um quadro de memória física disponível no sistema. O campo `free` indica se o frame está disponível para alocação. Quando alocado, armazena o `pid` do processo proprietário e o endereço virtual `vaddr` mapeado. Esta estrutura é essencial para:
    - Rastrear quais frames estão livres (busca determinística O(nframes))
    - Identificar qual processo e página virtual ocupam cada frame físico
    - Implementar o algoritmo de segunda chance (clock hand percorre este array)

    **Justificativa:** Um array indexado por número de frame permite acesso O(1) para atualizar o estado de um frame específico e busca linear simples para encontrar o primeiro frame livre, garantindo comportamento determinístico conforme especificado.

    **b) `page_info_t` - Informações de Páginas Virtuais:**
    ```c
    typedef struct page_info {
        pid_t pid;
        void *vaddr;
        int disk_block;        /* Disk block assigned to this page (-1 if none) */
        int frame;             /* Physical frame (-1 if not resident) */
        int reference_bit;     /* For second chance algorithm */
        int was_resident;      /* 1 if page was ever resident (has data on disk) */
        struct page_info *next;
    } page_info_t;
    ```
    Esta estrutura representa uma página virtual alocada a um processo. É organizada em listas encadeadas, uma por processo. Armazena:
    - `disk_block`: Bloco de disco reservado para esta página (sempre alocado em `pager_extend`)
    - `frame`: Frame físico atual (-1 se não residente)
    - `reference_bit`: Bit de referência para algoritmo de segunda chance
    - `was_resident`: Flag que indica se a página já foi residente (distingue páginas novas de páginas paged-out)

    **Justificativa:** Lista encadeada por processo permite crescimento dinâmico conforme páginas são alocadas, sem desperdiçar memória. O campo `was_resident` é crucial para decidir entre `mmu_zero_fill` (página nova) e `mmu_disk_read` (página paged-out), seguindo o princípio de minimização de trabalho.

    **c) `process_info_t` - Gerenciamento por Processo:**
    ```c
    typedef struct {
        page_info_t *pages;
    } process_info_t;
    ```
    Array `processes[]` indexado por PID, onde cada elemento aponta para a lista de páginas do processo. Permite acesso rápido às páginas de um processo específico.

    **Justificativa:** Indexação por PID permite busca O(1) do processo, e a lista encadeada de páginas permite iteração eficiente sobre todas as páginas de um processo durante `pager_destroy`.

    **d) `disk_blocks[]` - Gerenciamento de Blocos de Disco:**
    Array de inteiros onde `disk_blocks[i] = 1` indica que o bloco `i` está livre, e `disk_blocks[i] = 0` indica alocado. Sempre que uma página é criada em `pager_extend`, um bloco é reservado.

    **Justificativa:** Estrutura simples que permite busca determinística do primeiro bloco livre em O(nblocks), garantindo comportamento determinístico. A reserva antecipada em `pager_extend` garante que sempre haverá espaço em disco para páginas, mesmo que não haja frames físicos disponíveis.

    **e) Variáveis Globais de Estado:**
    - `clock_hand`: Índice atual no algoritmo de segunda chance, percorre circularmente o array `frames[]`
    - `pager_mutex`: Mutex para sincronização thread-safe de todas as operações do paginador

    **Justificativa:** O `clock_hand` implementa o algoritmo de segunda chance de forma determinística, sempre começando do último ponto e percorrendo em ordem. O mutex garante que operações concorrentes não corrompam estruturas de dados compartilhadas.

    2. Descreva o mecanismo utilizado para controle de acesso e modificação às páginas.

    O controle de acesso e modificação é implementado através de um mecanismo de permissões progressivas combinado com detecção de falhas de página, permitindo rastrear acessos para o algoritmo de segunda chance.

    **a) Estados de Permissão e Transições:**

    As páginas podem estar em três estados de permissão:
    1. **PROT_NONE**: Página sem permissões. Usado quando:
       - Página recebe segunda chance no algoritmo de clock (linha 105)
       - Permite detectar próximo acesso através de falha de página

    2. **PROT_READ**: Página com permissão apenas de leitura. Usado quando:
       - Página é alocada pela primeira vez (linha 181 em `allocate_frame_for_page`)
       - Permite leitura, mas escrita causará falha de página

    3. **PROT_READ | PROT_WRITE**: Página com permissão completa. Usado quando:
       - Processo tenta escrever em página com apenas PROT_READ (linha 298 em `pager_fault`)
       - Página recebe acesso após segunda chance (linha 298)

    **b) Fluxo de Alocação e Primeiro Acesso:**

    Quando `pager_extend` é chamado:
    - Apenas reserva bloco de disco e cria estrutura `page_info_t`
    - **NÃO** aloca frame físico (alocação lazy)
    - **NÃO** mapeia página (frame = -1)

    Quando processo acessa página pela primeira vez (`pager_fault`):
    1. Se `page->frame < 0`: Página não está residente
       - Chama `allocate_frame_for_page()` que:
         - Busca frame livre ou evicta um usando segunda chance
         - Se `was_resident == 0`: chama `mmu_zero_fill()` (página nova)
         - Se `was_resident == 1`: chama `mmu_disk_read()` (página paged-out)
         - Mapeia com `mmu_resident(pid, vaddr, frame, PROT_READ)`
         - Define `reference_bit = 1`
    2. Se acesso for escrita: causa nova falha de página
    3. Em nova falha: `pager_fault` detecta `frame >= 0` e atualiza para `PROT_READ | PROT_WRITE`

    **c) Mecanismo de Detecção de Acesso (Segunda Chance):**

    O algoritmo de segunda chance precisa detectar quando uma página foi acessada. Isso é feito através de remoção e restauração de permissões:

    1. **Durante Eviction (linhas 102-106):**
       - Se `reference_bit == 1`: Página foi acessada recentemente
         - Limpa bit: `reference_bit = 0`
         - Remove permissões: `mmu_chprot(pid, vaddr, PROT_NONE)`
         - Página permanece residente, mas inacessível
       - Se `reference_bit == 0`: Página não foi acessada, pode ser evictada

    2. **Após Segunda Chance (linhas 293-300):**
       - Processo tenta acessar página com `PROT_NONE`
       - Causa falha de página → `pager_fault` é chamado
       - Detecta `page->frame >= 0` (página está residente)
       - Restaura permissões: `mmu_chprot(pid, vaddr, PROT_READ | PROT_WRITE)`
       - Define `reference_bit = 1` (página foi acessada)

    **d) Distinção entre Leitura e Escrita:**

    O paginador não distingue diretamente leitura de escrita nas falhas de página. Em vez disso:
    - Inicialmente mapeia com `PROT_READ`
    - Se acesso for leitura: funciona normalmente
    - Se acesso for escrita: causa falha de página (violação de proteção)
    - Nova chamada a `pager_fault` detecta página residente e atualiza para `PROT_READ | PROT_WRITE`

    Esta abordagem segue o princípio de minimização: evita upgrade desnecessário de permissões se página for apenas lida.

    **e) Thread Safety:**

    Todas as operações são protegidas por `pthread_mutex_lock(&pager_mutex)` no início de cada função pública (`pager_init`, `pager_create`, `pager_extend`, `pager_fault`, `pager_syslog`, `pager_destroy`). Isso garante que:
    - Múltiplas threads não modifiquem estruturas de dados simultaneamente
    - Operações atômicas sobre frames, páginas e blocos de disco
    - Estado consistente durante eviction e alocação

    **f) Comportamento em `pager_syslog`:**

    A função `pager_syslog` precisa ler memória do processo. Para isso:
    - Valida que todas as páginas no intervalo estão alocadas
    - Para cada página no intervalo:
      - Se não residente: chama `allocate_frame_for_page()` e `mmu_chprot(PROT_READ)`
      - Se residente: garante `PROT_READ` com `mmu_chprot()`
    - Lê dados diretamente de `pmem[frame * PAGESIZE + offset]`
    - Não modifica `reference_bit` (syslog não conta como acesso do processo)

    Este mecanismo garante que o paginador sempre sabe o estado de acesso das páginas, permitindo implementar corretamente o algoritmo de segunda chance enquanto minimiza trabalho desnecessário.
