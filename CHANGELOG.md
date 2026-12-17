# Novedades

## 1.2.5 - 2026-12-17

- **El panel de descargas ya no muestra un cuadrado negro cuando la ventana es chica.** El menú de
  `Ctrl+J` cuelga de la esquina superior derecha de la página; si la ventana está pegada a un borde
  de la pantalla y el menú no entra, WebView2 lo corre hacia adentro para que entre en el monitor, y
  en el hosting por composición ese movimiento deja los márgenes del diálogo negros y opacos (se ve
  un rectángulo negro detrás del panel, a veces sólo en la parte que se salió). Ahora tiny escucha
  cuándo ese diálogo aparece o se mueve en su propio proceso y, cada vez que queda corrido de su
  anclaje vertical, lo oculta y lo vuelve a mostrar en el mismo instante (las dos llamadas van
  seguidas, antes de que se pinte el cuadro siguiente): el rectángulo negro no llega a verse, los
  márgenes quedan transparentes y el panel aparece a la velocidad de siempre. También lo reasienta
  al volver a su anclaje (por ejemplo al limpiar el historial de descargas, que encoge el panel y lo
  mete de nuevo en la ventana), porque ese movimiento del runtime deja los márgenes negros igual.
- La versión sube a **1.2.5**.

## 1.2.4 - 2026-12-17

- **El borde de la silueta con color transparentado vuelve a quedar limpio.** Desde que el fondo de
  la página se pinta en un div (`#tiny-corner-backdrop`), la imagen se mezcla con ese fondo antes
  del filtro del color clave y los píxeles del antialias quedaban opacos como un halo oscuro
  alrededor de la figura, como si el recorte fuera rasposo. El estilo del color clave ahora también
  deja transparente ese div, como hacía con `html`/`body` antes de la 1.1.23, y el antialias queda
  como antes.
- La versión sube a **1.2.4**.

## 1.2.3 - 2026-12-15

- **Mover o redimensionar una ventana la deja en primer plano.** El press que arranca el gesto lo
  traga el hook del ratón, así que Windows nunca activaba la ventana: al soltarla, `Ctrl+Alt+C` y
  los demás atajos por ventana apuntaban a la otra copia de tiny. Ahora el gesto pide el primer
  plano por un mensaje a la ventana, igual que un clic normal, y cubre también el redimensionado
  desde el halo.
- **La carpeta que se abre desde el panel de descargas ya queda en primer plano.** `Ctrl+J` abre
  el diálogo de descargas de WebView2; en el hosting por composición esa ventana pertenece al
  proceso de tiny y no al del motor, así que al abrir la carpeta desde ahí Windows la dejaba
  detrás de todo y sin foco. Ahora el clic sobre ese panel le entrega a Windows el permiso de
  primer plano en el momento del clic, y la carpeta (o lo que se abra desde ahí) sale enfocada y
  adelante, como con el hosting con ventana de la 1.1.22.
- La versión sube a **1.2.3**.

## 1.2.2 - 2026-12-15

- **Mostrar una ventana recién oculta ya no deja la página congelada.** `TrySuspend` es
  asíncrono: si la ventana se vuelve a mostrar antes de que termine, el callback dejaba el
  motor suspendido con la página a la vista, el cursor se quedaba con la mano en toda la
  ventana y los clics no entraban. Ahora al mostrar se consulta `IsSuspended` en el motor y se
  llama `Resume` si hace falta, y el callback de `TrySuspend` reanuda solo si la ventana ya está
  visible.
- La versión sube a **1.2.2**.

## 1.2.1 - 2026-12-11

- **Las opciones se leen de verdad.** `LoadSettings` comparaba la línea entera del `.ini`
  (`NoOverlap=1`) con el nombre de la clave, así que ningún valor entraba nunca: los seis
  interruptores arrancaban en los de fábrica y `ShareSettings` devolvía las demás ventanas a ellos.
  Ahora la clave se separa antes de comparar, y `SaveSettings` no escribe el `KeyRange` que trajo un
  `.to`: ese margen es de la ventana, no de la app.
- **Ocultar la ventana desarma el gotero.** `HideInstance` no llamaba `StopPicking`, así que una
  ventana oculta seguía con la captura del ratón y el timer de 40 ms muestreando la pantalla, y al
  volver el gotero aparecía armado sin que lo hubieras pedido.
- La versión sube a **1.2.1**.

## 1.2.0 - 2026-12-10

Pasada de rendimiento completa sobre la arquitectura del `BREAKING CHANGE` (21 unidades de
traducción): la misma funcionalidad, con cada camino caliente medido antes y después. Sin funciones
nuevas ni cambios de uso.

- **La ventana oculta dejó de consumir CPU.** `HideInstance` suspende el motor de WebView2
  (`TrySuspend`) después de ocultarlo y `ShowInstance` lo reanuda: con todas las ventanas ocultas, el
  uso pasa de **94,2 % de un núcleo a 0,18 %**.
- **La barra se refresca en sitio**: el documento se arma con una sola pasada de tokens (19 barridos
  de 15 KB → 1), y el estado de instalación, los contenedores, el atajo del escritorio y el clip se
  cachean. El refresco baja de **75,5 ms a 1,41 ms**.
- **El fit lo dispara la página**: un `ResizeObserver` en el documento postea el ancho real en vez de
  que el host recorra el DOM con tres pasadas de timers. Abrir pasa de **313,7 ms a 57,1 ms**, y una
  página que crece, de **1,52 s a 0,66 s**.
- **El halo y el clip** salen de una sola fórmula de la superelipse; el halo no se mueve ni
  reconstruye si el rectángulo, el pin y el radio no cambiaron, y durante el arrastre la banda se
  aparta (se paga una vez al empezar y otra al soltar). El hit-test lee el DPI una vez y desenrolla
  las potencias: **~45 ns por movimiento**.
- **Las instancias se buscan por clase** (`FindWindowExW`) en vez de recorrer todo el escritorio:
  **171–177 µs por llamada → ~4 µs**, en 11 sitios (`Ctrl+Alt+A`, duplicar, contenedores).
- **El empuje de vecinos** usa `SWP_ASYNCWINDOWPOS` y no bloquea el arrastre mientras la otra ventana
  está ocupada.
- **La tira flotante** re-layouta su documento solo cuando cambia de tamaño; **las opciones** y **cada
  slot del `.to`** se leen de una sola pasada del ini (7 lecturas → 1 y 15–17 → 1).
- **El slider de esquinas** reconstruye la forma una vez por frame (`kCornerTimer`, 16 ms) y no una
  vez por evento `input`.
- **El build** compila en paralelo y solo lo cambiado: **86,3 s → 22,6 s** limpio y **76,4 s → 9,1 s**
  sin cambios.
- **Las esquinas** quedan fijas al radio configurado: el zoom de la página ya no las escala
  (`g_cornerZoom` eliminado).
- La versión sube a **1.2.0**.

## 1.1.40 - 2026-12-09

- **El cursor del gotero es ahora un gotero de pixel art**, en el estilo de la familia Graphen: una
  rejilla estricta de 32×32, contorno blanco de un píxel, bombilla, collar ancho, tubo de vidrio y
  boquilla corta; el color que se toma es el líquido del tubo. La punta sigue siendo el punto exacto
  que lee el píxel.
- El glifo es un mapa literal de 32×32 (una letra por píxel) y el cursor reusa su DIB y su máscara,
  pintando desde una base precalculada: mover el gotero armado ya no rearma la imagen en cada punto.
- La versión sube a **1.1.40**.

## 1.1.39 - 2026-12-05

- **El tooltip de los enlaces sigue a la ventana.** El motor de WebView2 guarda la posición de la
  ventana para colocar sus propios popups (el globo con la URL al pasar sobre un enlace, los
  desplegables); en el hospedaje por composición no tiene una ventana hija de la que leerla, así que el
  globo se quedaba donde nació la ventana aunque se moviera. Ahora tiny le avisa en cada movimiento
  (`NotifyParentWindowPositionChanged`).
- La versión sube a **1.1.39**.

## 1.1.38 - 2026-12-05

- **`Ctrl+Alt+F` ahora es un switch** del paso del ratón: enciende y apaga. **`Ctrl+Alt++` y
  `Ctrl+Alt+-`** suben y bajan la opacidad de 5 en 5 (20–100 %). Los dos actúan sobre la ventana que
  apunta el puntero, o sobre la que está en uso si el puntero no está sobre ninguna.
- Encender el paso con el panel de opciones abierto cierra el panel: con los clics pasando por detrás
  no se podría usar.
- La versión sube a **1.1.38**.

## 1.1.37 - 2026-12-05

- **Opacidad global y paso del ratón, por ventana y con el gotero intacto.** El slider **Opacidad**
  (20–100 %) del panel de la página baja toda la ventana; los colores que el gotero ya dejó
  transparentes siguen invisibles y el resto se vuelve translúcido, porque el filtro de la página y la
  opacidad de la ventana se multiplican, no se pisan.
- **Dejar pasar el mouse**: los clics van a la app de atrás. Se sale con **Alt+clic** sobre la ventana
  o **Ctrl+Alt+F**; la opacidad se queda como estaba.
- Mientras el gotero está armado la ventana se muestra al 100 % para que el color escogido sea el de
  la página; al terminar vuelve a su opacidad.
- Las dos cosas viajan en el `.to` (`Alpha` y `Pass`) y las heredan los duplicados (Ctrl+Alt+D y
  Ctrl+clic); un peek nace normal. La versión sube a **1.1.37**.

## 1.1.36 - 2026-12-05

- **Se intercambiaron `Ctrl+Alt+A` y `Ctrl+Alt+C`.** `Ctrl+Alt+A` ahora oculta todas las ventanas (de
  *all*) y `Ctrl+Alt+C` arma el gotero (de *colour*). Nada más cambia.
- La versión sube a **1.1.36**.

## 1.1.35 - 2026-12-05

- **Inicio automático de .to.** Todo `.to` que esté en `%LOCALAPPDATA%\tinybrowser\startup\` se abre
  al iniciar Windows, en orden alfabético, y si es compuesto vuelve el grupo entero. La carpeta es la
  lista: agregar es guardar ahí, quitar es sacar el archivo. En las opciones, **Guardar al inicio**
  guarda la ventana actual —o el grupo linkeado— como `startup\<sitio>.to` sin diálogo, y **Abrir
  carpeta** la muestra en Explorer. Una actualización no reabre los .to: solo el arranque de sesión
  lleva `--startup`.
- La versión sube a **1.1.35**.

## 1.1.34 - 2026-12-05

- **.to por slots y ventanas linkeadas.** El `.to` abre con la cabecera `[tiny]` que identifica el
  archivo y después una sección `[slot0]`, `[slot1]`… por ventana, cada una con su dirección,
  rectángulo, zoom, colores y contenedor. `Ctrl+Alt+L` marca la ventana con un borde azul y
  `Ctrl+Alt+G` sobre una marcada guarda todo el grupo, en el orden en que se linkearon; al abrirlo se
  abre una ventana por slot. Una ventana sola es solo `[slot0]`, y `Ctrl+Alt+G` sobre una ventana sin
  marcar sigue guardando solo esa. El formato viejo, que solo tenía `[tiny]` sin slots, deja de
  leerse.
- La versión sube a **1.1.34**.

## 1.1.33 - 2026-12-05

- **Atajos numéricos.** `Ctrl+Alt+Mayús+0…9` guarda la ventana actual como `0.to` … `9.to` en
  `%LOCALAPPDATA%\tinybrowser\shortcuts\`, sin diálogo; `Ctrl+Alt+0…9` abre ese atajo desde cualquier
  programa, incluso con tiny cerrado (lo atiende el listener), y si el número nunca se guardó no hace
  nada. Son `.to` normales: vuelven con la dirección, el tamaño, el zoom y los colores.
- La versión sube a **1.1.33**.

## 1.1.32 - 2026-12-05

- **La X de la tira cierra solo la tira por defecto.** La barra flotante que abre `Ctrl+Alt+S` ya no
  cierra la ventana al pulsar su X: la esconde, igual que el propio atajo. Una opción global nueva en
  el panel ("La X de la tira cierra la ventana") devuelve el comportamiento anterior y no viaja en los
  `.to`. La X de la ventana inicial sigue cerrando esa ventana, porque es la barra y no tiene página.
- La versión sube a **1.1.32**.

## 1.1.31 - 2026-12-05

- **"No solapar ventanas" queda apagado de fábrica.** La opción sigue en el panel y se puede activar;
  solo cambia el valor con el que arranca una instalación nueva o una que no tenga la clave en
  `tinybrowser.ini`. "Al arrastrar, empujar otras" queda deshabilitada en su lugar, como antes.
- La versión sube a **1.1.31**.

## 1.1.30 - 2026-12-05

- **El skeleton redondea sus bordes y abre una dona en el centro.** El bloque de carga ahora tiene
  las esquinas redondeadas y un calado real en forma de dona (un hueco, no una forma pintada): el
  diámetro exterior es dos tercios del lado corto del bloque, con un tope de 72 px, y el radio del
  hueco es un tercio del exterior, o sea la mitad del grosor del anillo. El calado se abre en la
  tarjeta y deja ver el azul oscuro del margen del propio bloque (no el escritorio), y se mantiene
  hasta que la página avisa que terminó.
- La versión sube a **1.1.30**.

## 1.1.29 - 2026-12-05

- **Skeleton al nacer una ventana con página.** Las ventanas que abren una dirección (duplicado,
  Ctrl+Shift+click, `.to` por doble clic o desde el bar, peek/link) muestran desde el primer frame un
  único bloque oscuro con el margen de la ventana, mientras WebView2 arranca y la página carga;
  desaparece cuando la página avisa que terminó (`NavigationCompleted`). El bloque lo pinta el host
  antes de que exista el motor y la página toma el relevo con el mismo dibujo.
  La barra de inicio no lo usa: ya tiene su propia interfaz.
- La versión sube a **1.1.29**.

## 1.1.28 - 2026-12-04

- **Ctrl+click abre el peek y Ctrl+Shift+click la tiny normal.** Se intercambiaron: el gesto corto
  para leer y cerrar, el gesto con Shift para quedarse con la página.
- La versión sube a **1.1.28**.

## 1.1.27 - 2026-12-04

- **Peek: una ventana para leer y cerrar.** `Ctrl+Alt+P` abre en una ventana temporal el link que
  tengas en el portapapeles; `Ctrl+Shift+click` sobre un link hace lo mismo sin salir de la página.
  Si la ventana pierde el foco se cierra sola (o con `Esc`). Para quedarte con la página, el
  `Ctrl+click` de siempre abre una tiny normal. `tinybrowser.exe --peek <url>` es la misma cosa desde
  la línea de comandos.
- La ventana peek no ocupa la barra de tareas ni el Alt+Tab; nace encima, con las esquinas, el halo y
  el tamaño de la ventana que la abre.
- La versión sube a **1.1.27**.

## 1.1.26 - 2026-12-04

- **Voltear la ventana.** `Ctrl+Alt+H` espeja el render horizontalmente y `Ctrl+Alt+V` verticalmente;
  el contenido se ve al revés, pero la entrada se invierte en el mismo eje, así los clics, el scroll,
  el arrastre y el arrastre de archivos siguen cayendo donde se ven. El recorte y el halo no cambian.
- El volteo se guarda en el `.to` (`Flip`, bits H/V) y se copia al duplicar (`--flip-h`, `--flip-v`).
- La versión sube a **1.1.26**.

## 1.1.25 - 2026-12-04

- **La curvatura de las esquinas vive en el compositor.** La ventana pasa de DirectComposition a
  Windows.UI.Composition y recorta el visual del motor con una `CompositionGeometricClip`: la misma
  superelipse n=5, con antialias, sin depender de la página. El zoom de la página ya no cambia la
  forma ni produce saltos: el recorte se calcula en el host, en DIPs, y solo se recalcula cuando
  cambia la ventana o el ajuste de la página.
- La página deja de recortarse con `clip-path`; sigue aportando el fondo base y ocultando la
  scrollbar en las ventanas redondeadas.
- El halo y la prueba de impacto usan el mismo radio visible, así que el resize sigue fuera de la
  ventana.
- La versión sube a **1.1.25**.

## 1.1.24 - 2026-12-03

- **El resize vive en el borde.** Cada ventana tiene un halo invisible de 4 px por fuera de su forma
  visible más el primer píxel hacia adentro (el borde que se ve): en los lados rectos es una banda
  por fuera del rect y ese píxel del borde; en las esquinas redondeadas sigue la misma superelipse,
  así que el clic pasa al escritorio si el puntero está a más de 4 px de la curva. El resto del
  contenido no tiene zona de resize: la página conserva su scrollbar y sus clics.
- **La esquina diagonal abarca 30 px de borde por lado** cuando el radio es menor de 30; con radio 30
  o más el tramo diagonal es todo el borde curvo y el cursor sigue la normal (axial cerca de los
  extremos, diagonal en el centro), así que una cápsula no pierde el resize de un solo eje.
- **El cursor se muestra en todo el halo.** El primer píxel hacia adentro lo atiende la ventana
  (`WM_SETCURSOR`); los 4 px de afuera los cubre una superficie propia, invisible y del tamaño justo
  del halo, encima de la ventana y debajo de lo que la tape: el cursor de resize se ve en toda la
  banda y el escritorio no lo pisa.
- El halo no toca las físicas: las colisiones, el empuje entre ventanas y el buscador de hueco para
  duplicar siguen midiendo el rectángulo de la ventana, no el halo.
- La versión sube a **1.1.24**.

## 1.1.23 - 2026-12-03

- **La ventana se dibuja siempre por composición.** El modo con ventana (el que se usaba cuando no
  había colores transparentes) ya no existe. Solo hacía falta para que funcionara el arrastre de
  archivos, y eso ahora lo resuelve la propia ventana, que recibe el arrastre y se lo pasa al motor:
  soltar un archivo en la página funciona también con colores transparentes. De paso se fue la
  recarga de la página cada vez que se activaba o quitaba la transparencia, porque ya no hay motor
  que recrear.
- **Las esquinas redondeadas tienen antialias.** La forma ya no la recorta una región de Windows —una
  máscara de un bit, sin antialias, que además no puede recortar una ventana compuesta—: la página se
  recorta a sí misma con la misma superelipse en sus propios píxeles y el borde se rasteriza suave.
  El deslizador, el tamaño en píxeles (0–256) y el tope de 10 px de la barra no cambian.
- La versión sube a **1.1.23**.

## 1.1.22 - 2026-12-03

- **Las esquinas ya no dependen del tamaño de la ventana.** El deslizador Esquinas pasa de porcentaje
  del lado corto a píxeles fijos (0–256, recortados a la mitad del lado más corto): redimensionar ya
  no encoge ni agranda la curva, y en una ventana chica la esquina conserva el tamaño elegido. Sigue
  siendo la superelipse n=5 de la 1.1.21. Un `.to` viejo trae `Radius` como porcentaje; se abre con
  ese número leído como píxeles, y si no queda bien se ajusta con el deslizador.
- **Las cuatro esquinas ahora son iguales.** La región de la ventana llevaba un píxel de más a la
  derecha y abajo; con una curva tan plana, ese píxel hacía que la esquina superior derecha y la
  inferior izquierda parecieran empezar más lejos de un lado que del otro. La región usa el rectángulo
  exacto de la ventana.
- La versión sube a **1.1.22**.

## 1.1.21 - 2026-12-03

- **Esquinas tipo Apple: la curva ahora es una superelipse.** El arco circular unía el lado recto con
  la esquina de golpe, a curvatura constante, y ahí se notaba el corte; la nueva curva (|x/a|⁵+|y/b|⁵=1)
  llega a curvatura cero justo donde toca el lado, así que la esquina y el borde se leen como una sola
  curva, más llena y más “premium”. El deslizador Esquinas no cambia: el mismo porcentaje, la misma
  extensión (100 % sigue siendo la mitad del lado corto); solo cambia cómo se curva. El borde sigue
  siendo el de una región de Windows, sin antialias, y el modo de colores transparentes no se toca.
- La versión sube a **1.1.21**.

## 1.1.20 - 2026-12-03

- **Cada ventana puede volverse “No ocultable”.** Se enciende con `Ctrl+Alt+O` o con la casilla del
  panel de Opciones, y desde entonces `Ctrl+Alt+C`, el icono de la bandeja y `Ctrl+Alt+W` la dejan en
  pantalla: las demás se ocultan y vuelven como siempre. El sentido de `Ctrl+Alt+C` solo cuenta las
  ventanas que sí pueden ocultarse, así que las ocultas siguen volviendo a la segunda pulsación
  aunque la protegida esté siempre visible. Cerrar no cambia: `X`, `Ctrl+Alt+X` y “Salir” la cierran.
- La propiedad es de la ventana y viaja en el `.to` (campo `NoHide`); un snapshot viejo abre como
  siempre, y `Ctrl+Alt+D` copia la propiedad, mientras que un enlace abierto con Ctrl+clic nace normal.
- La versión sube a **1.1.20**.

## 1.1.19 - 2026-12-03

- **Duplicar ya funciona con la ventana encima de la barra de tareas.** El buscador de hueco medía el
  espacio libre del monitor descontando la barra, y una ventana que se metía en esa franja arrastraba
  ese alto a los huecos de los lados: los descartaba a todos aunque hubiera monitor de sobra, así que
  no abría nada —ni con `Ctrl+Alt+D` ni con Ctrl+clic en un enlace, que comparten esa búsqueda—. Ahora
  el espacio disponible es el monitor completo; la barra de tareas no entra en ninguna cuenta.
- La versión sube a **1.1.19**.

## 1.1.18 - 2026-11-28

- **Los contenedores ya no se pierden al actualizar.** La lista del menú vivía en `tinybrowser.ini`,
  al lado del exe: correr desde otra copia (el build del repo, una copia en una USB) o desinstalar la
  borraba, mientras los perfiles quedaban en la carpeta de datos. Ahora vive en `containers.ini`, junto
  a esos perfiles, así que actualizar o desinstalar no la toca y todas las copias leen la misma. La
  primera vez arma el archivo con lo que hubiera en el `.ini` viejo y con los perfiles que ya existan
  en disco, así una lista perdida se rehace sola. Los nombres se guardan en Unicode, con acentos.
- La versión sube a **1.1.18**.

## 1.1.17 - 2026-11-28

- **Cerrar una ventana ya no puede colgar las demás.** El cierre desmontaba los motores dentro de
  `WM_DESTROY`, con la ventana ya destruida, y `Close()` es síncrono y bombea la cola de mensajes: lo
  que se despachara ahí re-entraba en una ventana a medio desmontar. Como todas las ventanas comparten
  un solo proceso de navegador (el perfil es uno), un atasco en ese punto dejaba congelada la página de
  las otras ventanas —lo que se ve como «cerré la segunda ventana y se colgó la primera»—. Ahora la
  ventana se oculta al instante y los motores se cierran desde el bucle de mensajes, con la ventana
  todavía viva; mientras se cierra no se obedece ningún otro comando, ni de la página ni de la tira.
- La versión sube a **1.1.17**.

## 1.1.16 - 2026-11-27

- **`Ctrl+Alt+T` ya no abre una ventana de más cuando hay una sin usar.** Si una ventana de tiny sigue
  en su pantalla inicial, sin haber abierto nunca una dirección, el atajo la trae al frente con el
  cursor en el campo de dirección —lo mismo que una ventana recién creada— en vez de abrir otra con la
  misma pantalla vacía. Si no hay ninguna así (todas usadas, ocultas o cerradas) abre una nueva como
  siempre.
- La ventana reutilizada conserva su lugar, su tamaño y su contenedor: lo único que se rehace es la
  pantalla inicial. Sirve cualquier ventana que esté en la calle, aunque esté detrás de otra
  aplicación, y si hay varias sin usar gana la que estaba más arriba.
- La versión sube a **1.1.16**.

## 1.1.15 - 2026-11-27

- **Los dos botones laterales del mouse navegan.** El de atrás hace lo mismo que `Ctrl+Alt+Z` y el de
  adelante va al otro lado, con el puntero sobre la ventana o sobre la tira. En la pantalla de inicio
  no hacen nada: ahí no hay página que recorrer.
- Cuenta la ventana que está debajo del puntero, no todas: si tiny está tapado por otra aplicación, el
  botón va a la de delante, como en cualquier navegador.
- La versión sube a **1.1.15**.

## 1.1.14 - 2026-11-27

- **La barra de inicio pierde la franja de puntos y el alto que ocupaba.** La ventana de inicio pasa
  de 141×77 a **141×66**: los dos botones de arriba quedan igual, con la lupa encima de la X, y el
  espacio que gastaba la franja ahora no está.
- La ventana se sigue moviendo desde la barra arrastrando sobre cualquier parte vacía de ella (la
  línea de la marca, los huecos entre botones); los botones y los paneles no arrastran.
- La versión sube a **1.1.14**.

## 1.1.13 - 2026-11-27

- **La pantalla de inicio se ve igual en cualquier monitor.** El ancho de la barra (141 px) y el de
  la página (160×90) son medidas de diseño, no píxeles del monitor. En un portátil al 125 % o 150 %
  la barra se abría con menos sitio del que necesita: los botones de la última fila quedaban cortados
  y la lupa descuadrada de la X. Ahora la ventana se abre al tamaño que le toca en cada pantalla, con
  todos los botones a la vista y la lupa justo encima de la X.
- Una ventana que se arrastra a un monitor con otro escalado toma el tamaño que Windows propone, así
  que no se encoge ni se recorta al cambiar de pantalla. La tira flotante sigue la misma regla.
- **La línea de la marca nombra también el perfil Default**, con un punto gris neutro. Antes quedaba
  vacía justo en las ventanas que no eligen contenedor, que son casi todas.
- La versión sube a **1.1.13**.

## 1.1.12 - 2026-11-23

- **Ctrl+clic en un enlace abre otra ventana de tiny.** El enlace se abre en una instancia nueva,
  del mismo tamaño y en el primer hueco libre al lado (el mismo reparto que `Ctrl+Alt+D`), en el
  mismo contenedor y con las mismas esquinas. La página nueva arranca limpia: no hereda los colores
  transparentados de la ventana desde la que hiciste clic.
- El gesto cuenta solo si el Ctrl+clic fue real. Una página que llame a `window.open` por su cuenta
  sigue cambiando la ventana actual, como antes; `target="_blank"` con clic normal también.
- Si no hay hueco libre no se abre nada, igual que al duplicar. Los enlaces que no son `http`/`https`
  (`mailto:`, `javascript:`, `blob:`) no abren ventana.
- La versión sube a **1.1.12**.

## 1.1.11 - 2026-11-23

- **Esquinas redondeadas por ventana.** El panel de Opciones tiene un deslizador **Esquinas** de 0 a
  100: en 0 la ventana sigue siendo el rectángulo de siempre, y en 100 cada esquina toma el radio
  máximo que permiten cuatro esquinas iguales —la mitad del lado más corto—, así que una ventana de
  160×90 queda como una cápsula y una de 60×60 como un círculo. Se ve mientras se arrastra, sin
  recargar la página.
- Es una propiedad de la ventana, como el pin: cada una tiene la suya, el `.to` la guarda, Ctrl+Alt+D
  la copia y `tiny.exe --radius N` la abre desde un acceso directo. No se escribe en el `.ini`.
- La barra de inicio limita su propio radio a 10 px para que el campo de dirección y los botones no
  queden cortados por la forma.
- La versión sube a **1.1.11**.

## 1.1.10 - 2026-11-20

- **Contenedores: una ventana puede tener todos sus datos aparte.** Cada ventana puede vivir en un
  contenedor con nombre, y el contenedor es un perfil del motor dentro de la misma carpeta de datos:
  cookies, sesiones, almacenamiento, caché, permisos e historial quedan separados, así que dos cuentas
  de Google pueden estar abiertas al mismo tiempo sin verse entre sí. No cuesta un navegador extra por
  contenedor, que es lo que costaría una carpeta de datos aparte.
- El contenedor se elige en el panel de Opciones —con la lista de los que ya existen y un nombre nuevo
  escrito en la misma línea— o desde el panel sobre la página. Cambiarlo recarga esa página en el otro
  perfil; la ventana, su tamaño y su zoom se quedan.
- La línea de la marca de la barra muestra el contenedor con su punto de color (nada en el perfil
  Default), el `.to` lo guarda y Ctrl+Alt+D duplica dentro del mismo contenedor. Desde un acceso
  directo también sirve `tiny.exe --container Trabajo`.
- Las ventanas que no eligen contenedor siguen en el perfil Default, que es la carpeta de siempre: no
  hay nada que migrar y no se pierde ninguna sesión.
- La versión sube a **1.1.10**.

## 1.1.9 - 2026-11-11

- **El clic ya no se lo queda tiny cuando la ventana está sin fijar y la tapa otra.** El programa
  escucha el mouse en todo el escritorio para poder redimensionar desde cualquier borde, y bastaba
  con que el punto del clic cayera dentro del rectángulo de tiny —aunque por delante hubiera otra
  ventana— para tragarse ese clic y convertirlo en un arrastre de borde: la ventana tapada se
  redimensionaba sola y el clic no llegaba a la aplicación de delante. Ahora el gesto solo empieza
  si el clic cae de verdad sobre tiny. En las ventanas fijadas no cambia nada, porque nada puede
  taparlas.
- **El cursor de redimensionar ya no depende de una clase en `<html>`.** Una web que reescribe esa
  clase en cada repintado —las que se redibujan solas lo hacen— dejaba los bordes sin cursor hasta
  sacar el puntero y volver a entrar. El cursor ahora vive en una hoja de estilo propia que la
  página no toca, y vuelve a ponerse sola si el repintado se la lleva.
- La versión sube a **1.1.9**.

## 1.1.8 - 2026-11-05

- **Cada ventana se puede fijar o dejar de fijar, con un botón de chincheta en la tira**, a la
  izquierda del aspa. Fijada es lo de siempre: por encima de todo. Sin fijar, la ventana pasa a ser una
  ventana normal de Windows: otras pueden taparla y, para no perderla cuando la tapa una maximizada,
  gana su hueco en la barra de tareas y en Alt+Tab. La tira se va con ella en el orden de capas.
  Empieza fijada en cada ventana nueva y es cosa de cada ventana, no una opción de la aplicación.
- **El `.to` guarda el pin.** `Ctrl+Alt+G` lo escribe y al abrir el archivo la ventana vuelve fijada o
  sin fijar, como estaba. Los `.to` viejos, que no lo dicen, abren fijados como siempre.
- La tira baja sus botones a 18 px para que la chincheta entre sin que se recorte nada: con siete
  botones mide 146 px y sigue cabiendo en la ventana de 160.
- La versión sube a **1.1.8**.

## 1.1.7 - 2026-11-05

- **La tira ya no se cierra al pulsar un botón.** Navegar, ir atrás o adelante cambia la página por
  debajo y la tira se queda donde está, con el campo siguiendo la dirección de la página (también si
  cambias de página con un enlace).
- **Opciones, ayuda e instalar se abren encima de la página, sin irse de ella.** El panel aparece como
  una capa sobre lo que estás viendo; al cerrarlo vuelves exactamente al mismo sitio, con el scroll y
  el estado de la página intactos: no navega y no recarga. Pulsar el mismo botón otra vez lo cierra, y
  también el aspa, un clic fuera o `Esc`.
- **La tira solo la quitan el atajo `Ctrl+Alt+S` y el aspa**, que además cierra la ventana.
- **Las flechas de atrás y adelante se apagan cuando no hay a dónde ir**, en vez de estar siempre
  encendidas: las consulta al motor después de cada página y al mostrar la tira. La de atrás no se
  enciende en el primer documento de la ventana, aunque la propia página ensucie su historial al
  cargar (WhatsApp Web lo hace): atrás solo aparece desde la segunda página de verdad.
- **Y se puede volver al comportamiento anterior.** En Opciones hay una casilla nueva, *La tira queda
  abierta*, marcada por defecto; al desmarcarla la tira se quita en cada pulsación, como antes. Es una
  opción de la app, así que todas las ventanas la comparten.
- La versión sube a **1.1.7**.

## 1.1.6 - 2026-11-05

- **`Ctrl+Alt+S` ya no te saca de la página.** En una ventana con página cargada abre una tira de una
  sola línea, la pantalla de inicio comprimida, flotando 4 px por encima de la ventana y centrada. La
  tira mide lo que miden sus botones, nunca más que la ventana: los botones mandan, y el campo de URL
  (con su botón de ir) solo aparece si la ventana es lo bastante ancha para que quepa todo; si no,
  simplemente no está. Encima de las demás ventanas y sin tocar el tamaño ni las colisiones. Lo que
  aun así no quepa se recorre en horizontal, con la rueda. El `Ctrl+Alt+S` la muestra y la oculta como
  un interruptor, y en cuanto el ratón no está encima baja a media transparencia, con una transición
  corta, y vuelve a opaca al pasar por ella. En una ventana sin página, el atajo sigue abriendo la
  pantalla de inicio de siempre.
- La versión sube a **1.1.6**.

## 1.1.5 - 2026-11-05

- **`Ctrl+Alt+T` abre una ventana nueva aunque tiny no esté abierto.** Instalar deja un proceso
  invisible que arranca con Windows y espera ese atajo, sin ventana, sin motor y sin tocar la página
  que tengas delante. El atajo se registra como atajo global del sistema: si otro programa ya lo tiene
  tomado, gana ese y tiny no se queda con las teclas. Desinstalar lo apaga y borra el arranque
  automático junto con todo lo demás, así que no hay nada que configurar aparte.
- La versión sube a **1.1.5**.

## 1.1.4 - 2026-11-05

- **Los archivos del escritorio ya no parpadean al abrir una ventana nueva o duplicar.** Cada arranque
  revisaba la asociación de `.to` y avisaba a Windows aunque no hubiera cambiado nada, y Explorer
  recargaba iconos como si se pulsara F5. Ahora solo avisa cuando la asociación realmente cambia.
- La versión sube a **1.1.4**.

## 1.1.2 - 2026-11-04

- **La ventana se queda encima de la barra de tareas.** Al hacer clic en la barra, al hacer clic en el
  escritorio o al pulsar `Win+D`, tiny vuelve a ponerse delante en un frame en vez de quedarse detrás o
  de tardar unos 110 ms en recuperarse. El menú Inicio y el panel de notificaciones siguen pudiendo
  taparla, que es lo correcto.
- **Seleccionar texto arrastrando vuelve a funcionar.** El motor recibía los movimientos del ratón sin
  el botón pulsado y los tomaba por un simple hover; ahora cada evento lleva el estado real de los
  botones (y `Shift`/`Ctrl`, para extender una selección).
- **Arrastrar archivos a la página vuelve a funcionar en el modo normal.** Mientras no haya
  transparencia activa, la ventana usa el motor con ventana, que arrastra archivos de forma nativa; al
  elegir un color con la pipeta cambia al motor de composición, el único que puede hacer transparente
  un color. Ese cambio recarga la página de esa ventana y conserva su sitio, su tamaño y el zoom. En
  modo transparencia el arrastre de archivos sigue sin funcionar: es una limitación del motor de
  WebView2 en composición (issue #5124), no de la app.
- **Quitar ya no falla.** La desinstalación borra también `tinybrowser.ini` de la carpeta instalada: sin
  ese archivo la carpeta no quedaba vacía y Windows se negaba a eliminarla. Si otra copia está corriendo
  desde el exe instalado, se aparta a `%TEMP%` como ya se hacía con la propia.
- La versión sube a **1.1.2**: el panel de instalación la ofrece como **Actualizar** sobre la 1.1.1.

## 1.1.1 - 2026-11-04

- **`Ctrl+Alt+W` oculta una sola ventana**, la que estás usando, y el siguiente `Ctrl+Alt+W` devuelve
  esa misma en vez de esconder otra: un conmutador de una a la vez. `Ctrl+Alt+C` queda para todas
  (esconde si hay alguna a la vista, muestra si no hay ninguna).

## 1.1.0 - 2026-11-04

- **El icono vive en el área de notificaciones.** La ventana ya no ocupa un botón en la barra de tareas:
  queda **un solo icono para toda la app**, aunque haya varias copias abiertas. El clic izquierdo muestra
  u oculta todas (lo mismo que `Ctrl+Alt+C`), el clic derecho abre el menú con mostrar/ocultar todas,
  ventana nueva y salir, y el tooltip dice cuántas ventanas hay.
- En Windows 11 el icono nuevo aparece dentro del desplegable `^` del área de notificaciones hasta que lo
  arrastres una vez a la vista (o lo actives en Configuración → Personalización → Barra de tareas).
- **Opción "Solo en notificaciones"**, encendida de fábrica. Se cambia desde el panel de opciones y se
  aplica al momento, sin reiniciar: vale para todas las ventanas (`TrayOnly` en `tinybrowser.ini`).
  Apagada, el botón de la barra de tareas vuelve.
- El icono vuelve solo si el Explorador se reinicia, y si cierras la copia que lo tenía otra copia lo
  toma en el acto; se va con la última.
- La versión sube a **1.1.0**: el panel de instalación la ofrece como **Actualizar** sobre la copia
  1.0.0 que esté instalada.
